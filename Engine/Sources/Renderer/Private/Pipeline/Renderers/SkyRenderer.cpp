#include "SkyRenderer.h"
#include "../PipelineCommon.h"
#include "../FrameBlackboardTypes.h"
#include "GBufferRenderer.h"
#include "SkyRenderer.h"

#include "../../Sky/SkyAtmosphereRenderer.h"
#include "../../Sky/VolumetricCloudsPass.h"
#include "../../Sky/EnvironmentBackgroundPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <cstdint>
#include <cstring>
#include <ZnRenderer/ViewState.h>

namespace zen
{
	SkyRenderer::SkyRenderer(const RenderPipelineBuildContext& context)
		: _device{ context.device }
		, _atmosphere{ context.device, context.shaders, context.psoCache }
		, _environmentBackground{ context.settings.environmentBackground }
	{
		_volumetricCloudsPass = std::make_unique<VolumetricCloudsPass>(context.device, context.shaders, context.psoCache);
		_environmentBackgroundPass = std::make_unique<EnvironmentBackgroundPass>(context.device, context.shaders, context.psoCache);
	}

	SkyRenderer::~SkyRenderer()
	{

	}

	void SkyRenderer::AddCloudShadowMap(RenderFrame& ctx)
	{
		CloudShadowMapOutput& cloudShadow{ ctx.blackboard.Create<CloudShadowMapOutput>() }; // 積まないフレームは valid=false
		const RenderScene* const scene{ ctx.scene };
		if (GCVarVolumetricClouds.Get() != 1 || !ctx.view.GetSettings().IsShown(ShowFlags::VolumetricClouds)
			|| !SceneWantsVolumetricClouds(scene)
			|| !ctx.settings.environmentBackground || !ctx.view.GetSettings().showEnvironmentBackground)
		{
			return;
		}
		const SkyAtmosphereParams defaultSkyParams{};
		const SkyAtmosphereParams& skyParams{ scene != nullptr
			? scene->GetSkyAtmosphereFeature().Parameters() : defaultSkyParams };
		ApplySceneCloudParams(scene);
		cloudShadow = _volumetricCloudsPass->AddShadowMapPass(ctx.graph, skyParams,
			scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr, ctx.view);
	}

	FrameSkyLuts SkyRenderer::AddPasses(RenderFrame& ctx)
	{
		const bool pathTracerActive{ ctx.blackboard.Get<FrameSceneColor>().pathTraced };
		const FrameLightInputs& lightInputs{ ctx.blackboard.Get<FrameLightInputs>() };
		const RGTextureHandle sceneColorIn{ ctx.blackboard.Get<FrameSceneColor>().color };
		const RGTextureHandle sceneDepthIn{ ctx.blackboard.Get<FrameSceneColor>().depth };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		FrameSkyLuts skyLuts{}; // スカイ非アクティブ時は無効 = 透過率 1
		// 正射影ビュー(軸固定 Top/Front 等): 空・雲・環境背景は透視レイ復元(w=0 の方向逆射影)前提
		// のため積まない = DCC 同様の無地背景。IBL(ライティングへの寄与)は ResolveLightingInputs
		// 側で解決済みなので陰影には影響しない。判定は viewToClip の w 行(列優先 m[11])。
		{
			if (view.IsOrthographic())
			{
				return skyLuts;
			}
		}
		RGTextureHandle sceneColor{ sceneColorIn };
		const RGTextureHandle sceneDepth{ sceneDepthIn };
		const DirectionalLightFeature* const directionalLights{ lightInputs.directionalLights };
		const SkyLightFeature* const skyLight{ lightInputs.skyLight };
		const bool skyLightReady{ lightInputs.skyLightReady };

		// ---- スタジオ背景モード(environmentBackground=false。サムネイル/プレビュー): 環境は IBL に
		//      だけ使い、背景は無地のチェッカーボード。大気散乱・雲も背景装飾なので積まない。 ----
		if (!pathTracerActive && (!_environmentBackground || !view.GetSettings().showEnvironmentBackground))
		{
			if (scene != nullptr && scene->GetSkyLightFeature().HasCubeSource())
			{
				scene->GetSkyLightFeature().UpdateEnvironmentCapture(graph); // IBL 焼き直しは従来どおり
			}
			sceneColor = _environmentBackgroundPass->AddCheckerPass(graph, sceneColor, sceneDepth, view);
			ctx.blackboard.Get<FrameSceneColor>().color = sceneColor;
			return skyLuts;
		}

		// ---- HDR 環境マップモード(cooked TextureCube): SkyLight に外部キューブが設定されたシーンは
		//      大気散乱を止め、IBL はソース変更時のみ焼き直し、背景はキューブを直接描く。 ----
		if (!pathTracerActive && scene != nullptr && scene->GetSkyLightFeature().HasCubeSource())
		{
			SkyLightFeature& environmentSkyLight{ scene->GetSkyLightFeature() };
			environmentSkyLight.UpdateEnvironmentCapture(graph); // ソース変更後の初回だけキャプチャが積まれる
			sceneColor = _environmentBackgroundPass->AddPass(graph, sceneColor, sceneDepth,
				environmentSkyLight.CubeSourceSrv(), view, environmentSkyLight.CubeSourceYaw(),
				environmentSkyLight.CubeSourceRadianceScale(), view.GetSettings().environmentBackgroundBlur);
			}
		// ---- スカイ大気散乱: LUT 生成(CS ×4)→ HDR シーンカラーへフルスクリーン合成。未設定ならスキップ。
		//      入出力は FrameSceneColor::color / sceneDepth。 ----
		else if (!pathTracerActive && scene != nullptr && scene->GetSkyAtmosphereFeature().IsActive())
		{
			const SkyAtmosphereRenderer::Output sky{ _atmosphere.AddPasses(graph, scene->GetSkyAtmosphereFeature(), directionalLights,
				GCVarSkyLight.Get() != 0 ? &scene->GetSkyLightFeature() : nullptr, view, sceneColor, sceneDepth) };
			sceneColor = sky.sceneColor;
			skyLuts.transmittance = sky.transmittanceLut;
			skyLuts.aerialPerspective = sky.aerialPerspectiveLut;
		}

		// ---- ボリューメトリック雲(r.VolumetricClouds): スカイの上へ premultiplied alpha で合成。 ----
		// 単位系(km/惑星半径)と太陽はスカイと共有する(スカイ非アクティブ時は既定パラメータ)。
		const int32_t volumetricCloudsMode{ GCVarVolumetricClouds.Get() };
		if (!pathTracerActive && volumetricCloudsMode != 0
			&& ctx.view.GetSettings().IsShown(ShowFlags::VolumetricClouds) && SceneWantsVolumetricClouds(scene))
		{
			const SkyAtmosphereParams defaultSkyParams{};
			const SkyAtmosphereParams& skyParams{ scene != nullptr
				? scene->GetSkyAtmosphereFeature().Parameters() : defaultSkyParams };
			ApplySceneCloudParams(scene);
			// 1=通常、2〜4=密度パイプラインの段階可視化(白黒)。
			const uint32_t cloudDebugMode{ volumetricCloudsMode >= 2 ? static_cast<uint32_t>(volumetricCloudsMode) : 0u };
			// 雲の環境光色 = 空 SH(プローブでなく純スカイ。雲は空中にあるのでシーンプローブは不適)。
			const uint32_t cloudAmbientShSrv{ skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex };
			// 大気透過率 LUT(スカイパスが同一グラフ内で公開。スカイ非アクティブ時は無効 = 透過率 1)。
			const RGTextureHandle skyTransmittanceLut{ skyLuts.transmittance };
			const RGTextureHandle skyAerialPerspectiveLut{ skyLuts.aerialPerspective };
			sceneColor = _volumetricCloudsPass->AddPasses(graph, skyParams, directionalLights, view,
				sceneDepth, sceneColor, cloudDebugMode, cloudAmbientShSrv, skyTransmittanceLut,
				skyAerialPerspectiveLut, ctx.state.cloudsHistory, ctx.state.cloudsDistanceHistory);
			}
		ctx.blackboard.Get<FrameSceneColor>().color = sceneColor;
		return skyLuts;
	}

	bool SkyRenderer::SceneWantsVolumetricClouds(const RenderScene* scene) const
	{
		if (scene == nullptr || GCVarCloudForceScene.Get() != 0)
		{
			return true;
		}
		return scene->VolumetricCloudsEnabled() && scene->GetVolumetricCloudsFeature().IsActive();
	}

	void SkyRenderer::ApplySceneCloudParams(const RenderScene* scene)
	{
		if (scene != nullptr && scene->GetVolumetricCloudsFeature().IsActive())
		{
			const VolumetricCloudsFeature& feature{ scene->GetVolumetricCloudsFeature() };
			_volumetricCloudsPass->ApplySceneParams(feature.Parameters(), feature.Revision());
			const CloudInfluenceNdf& influence{ feature.InfluenceNdf() };
			_volumetricCloudsPass->SetInfluenceNdf(influence.srvA, influence.srvB, influence.strength);
			_volumetricCloudsPass->SetBaseNoiseOverride(feature.BaseNoiseOverride());
		}
	}

}
