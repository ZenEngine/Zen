#include "SsaoNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"

#include "../../Lighting/SSAOPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	void SsaoNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// AfterGBuffer+50 = Shadow(+0)・Decal(+10。GBuffer を Modifies)の後。r.SSAO.Async で compute キューへ積むと、
		// 後続のグラフィックス作業(Environment 以降)と重なる。消費者(Lighting)の手前で自動 SyncPoint。
		// 2026-09-28: Shadow を G-Buffer 直後へ移した(VisBuffer リゾルブの async をシャドウのラスタと重ねるため)ので、
		// SSAO の async はシャドウとは重ならなくなった(どちらも既定 Off。RenderPipeline.md §2-1-f / §2-1-g)。
		builder.Phase(RenderPhase::AfterGBuffer, 50).Requires<GBufferProduct>().Produces<SsaoProduct>();
	}

	SsaoNode::SsaoNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_ssaoPass = std::make_unique<SSAOPass>(context.device, context.shaders, context.psoCache);
	}

	SsaoNode::~SsaoNode()
	{

	}

	void SsaoNode::BuildGraph(RenderFrame& ctx)
	{
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };

		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const GBufferOutput& gbuffer{ gbufferProduct.textures };

		// ---- SSAO(XeGTAO): 深度+法線から AO term(R8_Uint、255 = 遮蔽なし)を計算する。 ----
		// r.SSAO.Quality 0 で完全 Off = パス群を積まず ssaoTerm を無効のままにする。ライティングは
		// ssaoIndex 無効を「遮蔽なし(AO=1.0)」として扱うので追加分岐なしで正しく描ける。
		// TAA 有効時はノイズ位相を回してフレーム間で異なるサンプルを取らせる(TAA 蓄積で平滑化)。
		RGTextureHandle ssaoTerm{}; // 無効 = SSAO Off
		// 正射影ビュー(エディタの軸固定ペイン)は透視前提の再構成(tanHalfFov / near÷depth)が成り立たないので積まない。
		if (const int ssaoQuality{ GCVarSsaoQuality.Get() };
			ssaoQuality > 0 && view.Settings().IsShown(ShowFlags::Ssao) && !IsOrthographicView(view))
		{
			SsaoSettings settings{};
			settings.qualityLevel = std::clamp(ssaoQuality - 1, 0, 3);
			settings.temporalNoiseIndex =
				(EffectiveAaMode(view) == AaMode::Taa) ? static_cast<uint32_t>(view.FrameIndex() % 64) : 0u;
			// r.SSAO.Async: 3 パス(prefilter/main/denoise)を compute キューへ。入力は深度/法線の SRV だけ(ラスタ専用状態からの
			// 遷移は RenderGraph が直前のグラフィックスバッチ末尾へ移す)。
			const RenderGraph::AsyncComputeScope asyncScope{ graph, GCVarSsaoAsync.Get() != 0 };
			ssaoTerm = _ssaoPass->AddPasses(graph, view, gbuffer.depth, gbuffer.normal, settings);
		}
		ctx.Write<SsaoProduct>(ssaoTerm);
	}

}
