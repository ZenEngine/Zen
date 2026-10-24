#include "PathTracerNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "SkyNode.h"
#include "PathTracerNode.h"

#include "../../RayTracing/PathTracerPass.h"

#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnCore/Console/Console.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace zen
{
	namespace
	{
		// 肌のランダムウォーク(SubsurfaceScattering.md §8.10)。正解比較用。0 で肌も拡散面として描く(ぼかし無しの参照)。
		CVarInt GCVarPathTracerSssSteps(u8"r.PathTracer.SssSteps", 128,
			u8"パストレーサ: 肌の体積内ランダムウォークの散乱回数の上限(0 = 無効 = 肌も拡散面)。上限に達した経路は入口から拡散として出す");
	}

	void PathTracerNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::AfterLighting, 10)
			.Requires<LightInputsProduct>().Requires<SceneColorProduct>().Modifies<SceneColorProduct>().Produces<PathTracerStateProduct>();
	}

	PathTracerNode::PathTracerNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
		, _applyGlobalPathTracer{ context.settings.applyGlobalPathTracer }
	{
		_pathTracerPass = std::make_unique<PathTracerPass>(context.device, context.shaders, context.psoCache); // DXR 非対応なら内部で無効化
	}

	PathTracerNode::~PathTracerNode()
	{

	}

	void PathTracerNode::BuildGraph(RenderFrame& ctx)
	{
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		RGTextureHandle sceneColor{ sceneColorIn };
		const SkyLightFeature* const skyLight{ lightInputs.skyLight };
		const bool skyLightReady{ lightInputs.skyLightReady };
		const PointLightFeature* const pointLights{ lightInputs.pointLights };
		const SpotLightFeature* const spotLights{ lightInputs.spotLights };
		const DirectionalLightFeature* const directionalLights{ lightInputs.directionalLights };

		// ---- リファレンス・パストレーサ(r.PathTracer): シーンカラーをパストレース結果へ差し替える。 ----
		// 空はミスシェーディング(スカイキューブ)・AA/GI は蓄積が担うため、後続のスカイ/雲/デバッグ球/TAA は
		// スキップする。ラスタのライティングは消費者を失い graph の参照カウントで淘汰される(深度は
		// グリッド/ピッキングが読むので生きる)。露出/トーンマップは共通経路=ラスタと直接比較できる。
		// r.PathTracer はグローバル CVar のため、適用可否は desc の applyGlobalPathTracer で
		// viewport ごとに選ぶ(プレビュー/サムネイルは false)。
		const bool pathTracerActive{ _applyGlobalPathTracer && GCVarPathTracer.Get() != 0
			&& scene != nullptr
			&& _pathTracerPass->IsSupported() && scene->GetRayTracingScene().IsReady() };
		if (pathTracerActive)
		{
			const int32_t bounces{ GCVarPathTracerBounces.Get() };
			PathTracerSettings ptSettings{};
			ptSettings.maxBounces = static_cast<uint32_t>(std::clamp(bounces, 1, 16));
			ptSettings.radianceClamp = std::fmax(GCVarPathTracerClamp.Get(), 0.0f);
			ptSettings.subsurfaceMaxSteps = static_cast<uint32_t>(std::clamp(GCVarPathTracerSssSteps.Get(), 0, 1024));

			PathTracerInputs ptInputs{};
			ptInputs.tlasSrv = scene->GetRayTracingScene().TlasSrv();
			ptInputs.shadeTableSrv = scene->GetRayTracingScene().ShadeTableSrv();
			ptInputs.shadeTableOffset = scene->GetRayTracingScene().ShadeTableOffsetBytes();
			ptInputs.skyCubeSrv = skyLightReady ? skyLight->SourceCubemapSrv() : rhi::InvalidBindlessIndex;
			ptInputs.materials = &scene->GetMaterialSystem();
			ptInputs.directionalLights = directionalLights;
			ptInputs.pointLights = pointLights;
			ptInputs.spotLights = spotLights;
			ptInputs.subsurfaceProfileSrv = scene->GetSubsurfaceProfiles().SrvIndex();
			// RT の消費者ゲートで開けた直後などは面の焼きが追いついていない = その間の結果を蓄積に残さない。
			ptInputs.provisionalScene = scene->GetRayTracingScene().SurfacesPending();
			ptInputs.surfaceSettleSerial = scene->GetRayTracingScene().SurfaceSettleSerial(); // 上限の後に焼き上がったときもやり直す
			sceneColor = _pathTracerPass->AddPass(graph, ptInputs, view, ptSettings);
			ctx.Write<SceneColorProduct>(sceneColor);
			}

		ctx.Write<PathTracerStateProduct>(PathTracerStateProduct::Type{ pathTracerActive });
	}

	bool PathTracerNode::WouldOverride() const
	{
		return _applyGlobalPathTracer && GCVarPathTracer.Get() != 0 && _pathTracerPass != nullptr && _pathTracerPass->IsSupported();
	}

}
