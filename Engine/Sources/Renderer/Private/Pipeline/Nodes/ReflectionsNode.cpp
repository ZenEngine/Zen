#include "ReflectionsNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include "../../Lighting/ReflectionsPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <atomic>

namespace zen
{
	CVarInt GCVarReflectionsMode(u8"r.Reflections.Mode", 0,
		u8"反射の層: 0=従来(r.SSR) 1=プローブだけ 2=SSR(新経路・未実装=従来へ) 3=RT だけ 4=ハイブリッド(未実装=従来へ)");

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogReflectionsNode, Info, All);

		/** 落とした理由ごとに 1 回だけ警告する(同じ理由を毎フレーム出さない。要求を変えたら再び出る)。 */
		void WarnFallbackOnce(const ReflectionsMode requested, const char8_t* reason)
		{
			static std::atomic<int32_t> lastWarned{ -1 };
			const int32_t key{ static_cast<int32_t>(requested) };
			if (lastWarned.exchange(key) != key)
			{
				ZEN_LOG(LogReflectionsNode, Warning,
					u8"[Reflections] r.Reflections.Mode {Mode} を実行できないため従来の SSR で描きます(理由: {Reason})",
					key, reason);
			}
		}
	}

	void ReflectionsNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeLighting, 45)
			.Requires<GBufferProduct>().Requires<LightInputsProduct>().Requires<ProbeBakeProduct>()
			.Optional<VelocityProduct>() // テンポラル蓄積の再投影(SSR と同じ resolve / temporal)
			.Produces<ReflectionsProduct>();
	}

	ReflectionsNode::ReflectionsNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_pass = std::make_unique<ReflectionsPass>(context.device, context.shaders, context.psoCache);
	}

	ReflectionsNode::~ReflectionsNode()
	{

	}

	ReflectionsMode ReflectionsNode::RequestedMode() noexcept
	{
		return static_cast<ReflectionsMode>(std::clamp(GCVarReflectionsMode.Get(), 0, 4));
	}

	bool ReflectionsNode::RequestedModeTracesRays() noexcept
	{
		return RequestedMode() == ReflectionsMode::RtOnly;
	}

	ReflectionsMode ReflectionsNode::EffectiveMode(const RenderFrame& ctx)
	{
		const ReflectionsMode requested{ RequestedMode() };
		switch (requested)
		{
		case ReflectionsMode::Legacy:
		case ReflectionsMode::ProbesOnly:
			return requested;
		case ReflectionsMode::SsrOnly:
		case ReflectionsMode::Hybrid:
			WarnFallbackOnce(requested, u8"このモードは未実装");
			return ReflectionsMode::Legacy;
		case ReflectionsMode::RtOnly:
		{
			const ReflectionsNode* const node{ ctx.pipeline.FindNode<ReflectionsNode>() };
			if (node == nullptr)
			{
				return ReflectionsMode::Legacy; // このパイプラインに新経路が無い(プレビュー等 = enableSsr false。従来も積まれない)
			}
			if (!node->_device.SupportsRayTracing())
			{
				WarnFallbackOnce(requested, u8"GPU がレイトレースに非対応");
				return ReflectionsMode::Legacy;
			}
			if (!node->_pass->IsSupported())
			{
				// RT 対応機で PSO が作れなかった = 故障(非対応の縮退に混ぜない。計画 D8)。描画は従来へ落とすが、エラーとして出す。
				static std::atomic<bool> logged{ false };
				if (!logged.exchange(true))
				{
					ZEN_LOG(LogReflectionsNode, Error,
						u8"[Reflections] RT 対応の GPU で RT 反射の PSO を作れませんでした(シェーダ / ドライバの故障)。従来の SSR で描きます");
				}
				return ReflectionsMode::Legacy;
			}
			if (ctx.scene == nullptr || !ctx.scene->GetRayTracingScene().IsReady())
			{
				return ReflectionsMode::Legacy; // TLAS がまだ無い(シーンの最初のフレーム)。整えば次のフレームから RT
			}
			return requested;
		}
		}
		return ReflectionsMode::Legacy;
	}

	void ReflectionsNode::BuildGraph(RenderFrame& ctx)
	{
		if (EffectiveMode(ctx) != ReflectionsMode::RtOnly)
		{
			return; // 0 = SsrNode / 1 = 反射の層なし / 落とした要求 = SsrNode
		}
		// 反射の層は SSR と同じショーフラグで消す。正射影ビューは視線の向きを画素ごとに作れない(SSR と同じく積まない)。
		if (!ctx.view.Settings().IsShown(ShowFlags::Ssr) || IsOrthographicView(ctx.view))
		{
			return;
		}

		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const GiProbeVolume* const probeVolume{ OptionalProduct<ProbeBakeProduct>(ctx).volume };
		const RenderScene& scene{ *ctx.scene };
		const RayTracingScene& rtScene{ scene.GetRayTracingScene() };

		ReflectionsTraceInputs inputs{};
		inputs.tlasSrv = rtScene.TlasSrv();
		inputs.shadeTableSrv = rtScene.ShadeTableSrv();
		inputs.shadeTableOffset = rtScene.ShadeTableOffsetBytes();
		inputs.materials = &scene.GetMaterialSystem();
		inputs.skyCubeSrv = (lightInputs.skyLight != nullptr && lightInputs.skyLightReady)
			? lightInputs.skyLight->SourceCubemapSrv() : rhi::InvalidBindlessIndex;
		GpuDirectionalLight sun{};
		if (lightInputs.directionalLights != nullptr && lightInputs.directionalLights->TryGetFirstLight(sun))
		{
			// GpuDirectionalLight.direction は光の進む向き。ヒット面の照明は太陽へ向かう方向で受ける。
			inputs.sunDirection = Vector3f{ -sun.direction[0], -sun.direction[1], -sun.direction[2] };
			inputs.sunIlluminance = Vector3f{
				sun.color[0] * sun.intensity, sun.color[1] * sun.intensity, sun.color[2] * sun.intensity };
		}
		if (lightInputs.pointLights != nullptr)
		{
			inputs.pointLightBufferSrv = lightInputs.pointLights->BufferSrv();
			inputs.pointLightCount = lightInputs.pointLights->LightCount();
		}
		if (lightInputs.spotLights != nullptr)
		{
			inputs.spotLightBufferSrv = lightInputs.spotLights->BufferSrv();
			inputs.spotLightCount = lightInputs.spotLights->LightCount();
		}
		inputs.probeVolume = MakeProbeVolumeLightingParams(probeVolume);

		const SsrInputs gbuffer{ gbufferProduct.textures.depth, gbufferProduct.textures.normal, gbufferProduct.textures.rm,
			OptionalProduct<VelocityProduct>(ctx) };
		ctx.Write<ReflectionsProduct>(_pass->AddRtPasses(ctx.graph, ctx.view, gbuffer, ctx.width, ctx.height, inputs,
			ctx.state.reflectionsHistory));
	}
}
