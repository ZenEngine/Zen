#include "ShadowNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "ShadowNode.h"
#include "SkyNode.h"

#include "../../Shadow/CascadedShadowRenderer.h"
#include "../../Shadow/FarTerrainShadowRenderer.h"
#include <ZnRenderer/TerrainFeature.h>
#include "../../Shadow/LocalShadowRenderer.h"
#include "../../Shadow/MeshletShadowPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	void ShadowNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// G-Buffer 直後(Decal/SSAO より前)。シャドウは G-Buffer の深度しか読まないので、G-Buffer の色を待つ
		// Decal/SSAO より先に積める = VisBuffer リゾルブ(r.VisBuffer.ResolveAsync)がこのラスタと重なる。
		builder.Phase(RenderPhase::AfterGBuffer, 0)
			.Requires<DrawListsProduct>().Requires<GBufferProduct>().ModifiesIfPresent<MeshletShadowContextProduct>()
			.Produces<ShadowMapsProduct>();
	}

	ShadowNode::ShadowNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_shadowRenderer = std::make_unique<CascadedShadowRenderer>(context.device, context.shaders, context.psoCache);
		_farShadowRenderer = std::make_unique<FarTerrainShadowRenderer>(context.device, context.shaders, context.psoCache);
		_localShadowRenderer = std::make_unique<LocalShadowRenderer>(context.device, context.shaders, context.psoCache);
		_meshletShadowPass = std::make_unique<MeshletShadowPass>(context.device, context.shaders, context.psoCache);
	}

	ShadowNode::~ShadowNode()
	{

	}

	void ShadowNode::BuildGraph(RenderFrame& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };
		ShadowMapsProduct::Type shadowMaps{};
		shadowMaps.csmRenderer = _shadowRenderer.get();
		shadowMaps.localRenderer = _localShadowRenderer.get();
		MeshletShadowContextProduct::Type* const meshletShadowProduct{ ctx.TryMutable<MeshletShadowContextProduct>() };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const Span<const DrawPacket> shadowPackets{ drawLists.shadow };
		const MeshletShadowContext* const meshletShadow{
			meshletShadowProduct != nullptr && meshletShadowProduct->valid ? &meshletShadowProduct->context : nullptr };

		// ---- 受光面再投影オクルージョン(r.Shadow.Meshlet.Occlusion 2)の入力: 今フレームのシーン深度
		//      (AddShadowPasses は G-Buffer の後 = 確定済み)と、深度描画と同じジッタ入り行列の逆。 ----
		if (meshletShadow != nullptr && meshletShadowProduct->context.occlusionReproject)
		{
			meshletShadowProduct->context.sceneDepth = gbufferProduct.textures.depth;
			meshletShadowProduct->context.sceneWidth = ctx.width;
			meshletShadowProduct->context.sceneHeight = ctx.height;
			meshletShadowProduct->context.invMainViewProj = view.ViewProj().InverseFast();
		}

		// ---- CSM: 太陽(先頭 DirectionalLight)のカスケード深度パス群。r.Shadow=0/ライト無しは count=0
		//      (ライティング側で shadow=1 に落ちる=旧挙動)。packet は ShadowDepth リスト(洗い済み)。 ----
		ShadowOutput& sunShadow{ shadowMaps.sun };
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			GpuDirectionalLight sun{};
			const DirectionalLightFeature& dirFeature{ scene->GetDirectionalLightFeature() };
			if (dirFeature.TryGetFirstLight(sun) && dirFeature.FirstLightCastsShadows())
			{
				_shadowRenderer->Settings().distance = GCVarShadowDistance.Get();
				_shadowRenderer->Settings().sdsm = GCVarShadowSdsm.Get() != 0;
				// 真 SDSM(r.Shadow.SDSM.Gpu): 今フレームのシーン深度を渡すと GPU フィット(遅延ゼロ)。
				// AddShadowPasses は G-Buffer の後に呼ばれる(Render のステージ順)前提。
				const RGTextureHandle gpuFitDepth{
					(GCVarShadowSdsm.Get() != 0 && GCVarShadowSdsmGpu.Get() != 0)
						? gbufferProduct.textures.depth : RGTextureHandle{} };
				const Vector3f sunDirection{ sun.direction[0], sun.direction[1], sun.direction[2] };
				sunShadow = _shadowRenderer->AddPasses(graph, view, sunDirection, shadowPackets, meshletShadow, gpuFitDepth);

				// ---- 遠景影(地形カスケード): 近景の外側。地形が無ければ valid=false(ライティングは従来どおり)。 ----
				if (GCVarShadowFar.Get() != 0 && sunShadow.count > 0)
				{
					FarShadowSettings& farSettings{ _farShadowRenderer->Settings() };
					farSettings.distance = GCVarShadowFarDistance.Get();
					farSettings.normalBiasScale = GCVarShadowFarNormalBias.Get();
					farSettings.receiverHeightMargin = GCVarShadowFarReceiverHeight.Get();
					farSettings.casterReach = GCVarShadowFarCasterReach.Get();
					shadowMaps.farShadow = _farShadowRenderer->AddPass(graph, scene->GetTerrainFeature(), view.CameraPosition(), sunDirection);
				}
			}
		}

		// ---- ローカルライトシャドウ: スポット=先頭 4 灯 / ポイント=先頭 1 灯(r.Shadow に連動)。 ----
		LocalShadowOutput& localShadow{ shadowMaps.local };
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			localShadow = _localShadowRenderer->AddPasses(graph,
				&scene->GetSpotLightFeature(), &scene->GetPointLightFeature(),
				shadowPackets, meshletShadow, drawLists.shadowDistance);
		}
		ctx.Write<ShadowMapsProduct>(shadowMaps);
	}

}
