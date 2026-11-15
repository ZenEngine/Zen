#include "PipelineSteps.h"
#include "PipelineCommon.h"
#include "FrameBlackboardTypes.h"

#include "../Lighting/ReflectionsPass.h"
#include "../Lighting/SsrPass.h"
#include "../Lighting/SubsurfaceScatteringPass.h"
#include "../RayTracing/PathTracerPass.h"
#include "../Translucency/TranslucentPass.h" // TranslucentLightingInputs / GatherTranslucentLightingInputs

#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RiverFeature.h> // 水面変位バッファ(River.md §11)
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnRenderer/ViewState.h> // frame.state(SSR / 反射の履歴・常駐の露出状態)
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace zen
{
	CVarInt GCVarReflectionsMode(u8"r.Reflections.Mode", 0,
		u8"反射の層: 0=従来(r.SSR) 1=プローブだけ 2=SSR(新経路・未実装=従来へ) 3=RT だけ 4=ハイブリッド(未実装=従来へ)");

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogReflections, Info, All);

		// 肌のランダムウォーク(SubsurfaceScattering.md §8.10)。正解比較用。0 で肌も拡散面として描く(ぼかし無しの参照)。
		CVarInt GCVarPathTracerSssSteps(u8"r.PathTracer.SssSteps", 128,
			u8"パストレーサ: 肌の体積内ランダムウォークの散乱回数の上限(0 = 無効 = 肌も拡散面)。上限に達した経路は入口から拡散として出す");

		/** 落とした理由ごとに 1 回だけ警告する(同じ理由を毎フレーム出さない。要求を変えたら再び出る)。 */
		void WarnReflectionsFallbackOnce(const ReflectionsMode requested, const char8_t* reason)
		{
			static std::atomic<int32_t> lastWarned{ -1 };
			const int32_t key{ static_cast<int32_t>(requested) };
			if (lastWarned.exchange(key) != key)
			{
				ZEN_LOG(LogReflections, Warning,
					u8"[Reflections] r.Reflections.Mode {Mode} を実行できないため従来の SSR で描きます(理由: {Reason})",
					key, reason);
			}
		}
	}

	FrameLightInputs ResolveLightInputs(const RenderScene* const scene)
	{
		FrameLightInputs lightInputs{};
		// ライトは scene が所有する種別ごとの feature(保持型)の GPU バッファを pull する(scene 無しは件数 0)。
		lightInputs.pointLights = scene != nullptr ? &scene->GetPointLightFeature() : nullptr;
		lightInputs.spotLights = scene != nullptr ? &scene->GetSpotLightFeature() : nullptr;
		lightInputs.directionalLights = scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr;
		// スカイライト(IBL)。キャプチャ翌フレームから有効(未キャプチャ/準備前は invalid = シェーダ側で定数環境光へ)。
		const SkyLightFeature* const skyLight{ scene != nullptr ? &scene->GetSkyLightFeature() : nullptr };
		const bool skyLightReady{ skyLight != nullptr && GCVarSkyLight.Get() != 0 && skyLight->IsReadyForSampling() };
		// ローカル反射プローブ(複数・Sphere/Box 影響形状)。スカイを**基底レイヤー**に、ライティング側が
		// サイズ降順のペインターズ合成(ネスト対応)で上書きする。EnvBRDF LUT はシーン非依存なので SkyLight のものを共用。
		const ReflectionProbeFeature* const reflectionProbe{ scene != nullptr ? &scene->GetReflectionProbeFeature() : nullptr };
		const bool probeReady{ reflectionProbe != nullptr && reflectionProbe->AnyReady() };
		lightInputs.skyLight = skyLight;
		lightInputs.skyLightReady = skyLightReady;
		lightInputs.probeReady = probeReady;
		lightInputs.skyOnlyShSrv = skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex;
		lightInputs.skyIrradianceShSrv = lightInputs.skyOnlyShSrv;
		lightInputs.prefilteredEnvSrv = skyLightReady ? skyLight->PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex;
		lightInputs.envBrdfLutSrv = (probeReady || skyLightReady) && skyLight != nullptr
			? skyLight->EnvBrdfLutSrv() : rhi::InvalidBindlessIndex;
		lightInputs.reflectionProbeBufferSrv = probeReady ? reflectionProbe->ProbeBufferSrv() : rhi::InvalidBindlessIndex;
		lightInputs.reflectionProbeCount = probeReady ? reflectionProbe->ProbeCount() : 0;
		return lightInputs;
	}

	ReflectionsMode RequestedReflectionsMode() noexcept
	{
		return static_cast<ReflectionsMode>(std::clamp(GCVarReflectionsMode.Get(), 0, 4));
	}

	bool RequestedReflectionsModeTracesRays() noexcept
	{
		return RequestedReflectionsMode() == ReflectionsMode::RtOnly;
	}

	ReflectionsMode EffectiveReflectionsMode(const RenderFrame& frame, rhi::Device& device, const ReflectionsPass* const rtPass)
	{
		const ReflectionsMode requested{ RequestedReflectionsMode() };
		switch (requested)
		{
		case ReflectionsMode::Legacy:
		case ReflectionsMode::ProbesOnly:
			return requested;
		case ReflectionsMode::SsrOnly:
		case ReflectionsMode::Hybrid:
			WarnReflectionsFallbackOnce(requested, u8"このモードは未実装");
			return ReflectionsMode::Legacy;
		case ReflectionsMode::RtOnly:
		{
			if (rtPass == nullptr)
			{
				return ReflectionsMode::Legacy; // このパイプラインに新経路が無い(プレビュー等 = enableSsr false。従来も積まれない)
			}
			if (!device.SupportsRayTracing())
			{
				WarnReflectionsFallbackOnce(requested, u8"GPU がレイトレースに非対応");
				return ReflectionsMode::Legacy;
			}
			if (!rtPass->IsSupported())
			{
				// RT 対応機で PSO が作れなかった = 故障(非対応の縮退に混ぜない。計画 D8)。描画は従来へ落とすが、エラーとして出す。
				static std::atomic<bool> logged{ false };
				if (!logged.exchange(true))
				{
					ZEN_LOG(LogReflections, Error,
						u8"[Reflections] RT 対応の GPU で RT 反射の PSO を作れませんでした(シェーダ / ドライバの故障)。従来の SSR で描きます");
				}
				return ReflectionsMode::Legacy;
			}
			if (frame.scene == nullptr || !frame.scene->GetRayTracingScene().IsReady())
			{
				return ReflectionsMode::Legacy; // TLAS がまだ無い(シーンの最初のフレーム)。整えば次のフレームから RT
			}
			return requested;
		}
		}
		return ReflectionsMode::Legacy;
	}

	SsrResult AddSsr(RenderFrame& frame, SsrPass& pass, const ReflectionsMode effectiveMode)
	{
		// SSR は前フレームの最終 HDR を色ソースにする(SsrPass 内の履歴)。ミス時はライティング側で
		// ローカルプローブ→スカイへフォールバックするので、有効化しても絵が破綻しない層構造。
		// r.Reflections.Mode が 0 以外なら AddRtReflections が反射の層を作る(同じフレームに両方は走らせない)。
		// 実効モードが従来経路へ落ちたとき(未実装のモード・RT 非対応)は Legacy になっている。
		if (effectiveMode != ReflectionsMode::Legacy)
		{
			return {};
		}
		// 正射影ビューは Hi-Z 行進の線形化(near÷depth)・近平面クリップ・厚み判定が透視前提なので積まない。
		if (frame.scene == nullptr || GCVarSsr.Get() == 0
			|| !frame.view.Settings().IsShown(ShowFlags::Ssr) || IsOrthographicView(frame.view))
		{
			return {};
		}
		// velocity があれば反射面の履歴と交点の前フレーム色を動体の速度で再投影する。
		const GBufferOutput& gbuffer{ frame.blackboard.Get<FrameGBuffer>().textures };
		const SsrInputs inputs{ gbuffer.depth, gbuffer.normal, gbuffer.rm, frame.blackboard.Get<FrameVelocity>().texture };
		// denoiser(r.SSR.Denoiser 1)の履歴も view 状態から渡す(使うかは SsrPass が CVar で決める)。
		const SsrDenoiserHistories denoiser{ &frame.state.ssrMomentsHistory, &frame.state.ssrSurfaceHistory, &frame.state.ssrDepthHistory };
		SsrResult result{};
		result.ran = true;
		const SsrPass::FrameOutput output{ pass.AddPasses(frame.graph, frame.view, inputs, frame.width, frame.height,
			frame.state.ssrColorHistory, frame.state.ssrHistory, denoiser) };
		result.term = output.term;
		result.colorHistory = output.colorHistory;
		return result;
	}

	void AddSsrColorCapture(RenderFrame& frame, const SsrPass& pass, const SsrResult& ssr)
	{
		pass.AddSceneColorCapture(frame.graph, frame.blackboard.Get<FrameSceneColor>().color, frame.width, frame.height, ssr.colorHistory);
	}

	RGTextureHandle AddRtReflections(RenderFrame& frame, ReflectionsPass& pass, const ReflectionsMode effectiveMode)
	{
		if (effectiveMode != ReflectionsMode::RtOnly)
		{
			return {}; // 0 = AddSsr / 1 = 反射の層なし / 落とした要求 = AddSsr
		}
		// 反射の層は SSR と同じショーフラグで消す。正射影ビューは視線の向きを画素ごとに作れない(SSR と同じく積まない)。
		if (!frame.view.Settings().IsShown(ShowFlags::Ssr) || IsOrthographicView(frame.view))
		{
			return {};
		}
		const FrameLightInputs& lightInputs{ frame.blackboard.Get<FrameLightInputs>() };
		const RenderScene& scene{ *frame.scene }; // 実効モードが RtOnly = scene あり(EffectiveReflectionsMode が確かめている)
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
		inputs.probeVolume = MakeProbeVolumeLightingParams(frame.blackboard.Get<FrameProbeVolume>().volume);

		// テンポラル蓄積の再投影は SSR と同じ resolve / temporal(velocity があれば使う)。
		const GBufferOutput& gbufferTextures{ frame.blackboard.Get<FrameGBuffer>().textures };
		const SsrInputs gbuffer{ gbufferTextures.depth, gbufferTextures.normal, gbufferTextures.rm, frame.blackboard.Get<FrameVelocity>().texture };
		return pass.AddRtPasses(frame.graph, frame.view, gbuffer, frame.width, frame.height, inputs,
			frame.state.reflectionsHistory);
	}

	void AddSubsurface(RenderFrame& frame, SubsurfaceScatteringPass& pass, const RGTextureHandle sssDiffuse)
	{
		// ライティングが拡散を分離したフレームだけ積む(r.SSS Off / 正射影 / scene 無しは無効ハンドル)。
		if (!sssDiffuse.IsValid())
		{
			return;
		}
		// viewmode SssThickness の間、分離バッファには厚みが入っている(放射照度ではない)= ぼかして足さない。
		if (DebugLightingModeFromViewMode(frame.view.Settings().viewMode) == DebugLightingMode::SssThickness)
		{
			return;
		}
		// IGN の時間位相はテンポラル蓄積が走るフレームだけ回す(SSAO と同じ規約。蓄積無しで回すと肌が毎フレームちらつく)。
		// 方式の選択も同じ判定を使う: 蓄積が走らないビューは円盤のノイズが収束しないので分離型へ落とす(§8.9)。
		const uint32_t temporalNoiseIndex{ TemporalNoiseIndex(frame.view) };
		const bool temporalAccumulation{ TemporalAccumulationRuns(frame.view) };
		// プロファイルの表と分離型の核(ライティングと同じもの。PrepareSceneResources が転送済み)。
		const uint32_t profileBufferSrv{ frame.scene != nullptr
			? frame.scene->GetSubsurfaceProfiles().SrvIndex() : rhi::InvalidBindlessIndex };
		const uint32_t kernelBufferSrv{ frame.scene != nullptr
			? frame.scene->GetSubsurfaceProfiles().KernelSrvIndex() : rhi::InvalidBindlessIndex };
		// シーンカラーへ加算で描き込む(実体は変わらない = FrameSceneColor::color は同じハンドルのまま)。
		const GBufferOutput& gbuffer{ frame.blackboard.Get<FrameGBuffer>().textures };
		pass.AddPass(frame.graph, frame.view, frame.blackboard.Get<FrameSceneColor>().color, sssDiffuse,
			gbuffer.baseColor, gbuffer.rm, frame.blackboard.Get<FrameSceneColor>().depth, temporalNoiseIndex,
			profileBufferSrv, kernelBufferSrv, SubsurfaceScatteringPass::CurrentBlurSettings(temporalAccumulation));
	}

	bool WouldPathTrace(const RenderPipelineDesc& settings, const PathTracerPass& pass)
	{
		// r.PathTracer はグローバル CVar のため、適用可否は desc の applyGlobalPathTracer で viewport ごとに選ぶ
		// (プレビュー/サムネイルは false)。
		return settings.applyGlobalPathTracer && GCVarPathTracer.Get() != 0 && pass.IsSupported();
	}

	void AddPathTracer(RenderFrame& frame, PathTracerPass& pass)
	{
		const RenderScene* const scene{ frame.scene };
		// 空はミスシェーディング(スカイキューブ)・AA/GI は蓄積が担うため、後続のスカイ/雲/デバッグ球/TAA は
		// スキップする。ラスタのライティングは消費者を失い graph の参照カウントで淘汰される(深度は
		// グリッド/ピッキングが読むので生きる)。露出/トーンマップは共通経路 = ラスタと直接比較できる。
		const bool pathTracerActive{ WouldPathTrace(frame.settings, pass)
			&& scene != nullptr && scene->GetRayTracingScene().IsReady() };
		if (pathTracerActive)
		{
			const FrameLightInputs& lightInputs{ frame.blackboard.Get<FrameLightInputs>() };
			PathTracerSettings ptSettings{};
			ptSettings.maxBounces = static_cast<uint32_t>(std::clamp(GCVarPathTracerBounces.Get(), 1, 16));
			ptSettings.radianceClamp = std::fmax(GCVarPathTracerClamp.Get(), 0.0f);
			ptSettings.subsurfaceMaxSteps = static_cast<uint32_t>(std::clamp(GCVarPathTracerSssSteps.Get(), 0, 1024));

			PathTracerInputs ptInputs{};
			ptInputs.tlasSrv = scene->GetRayTracingScene().TlasSrv();
			ptInputs.shadeTableSrv = scene->GetRayTracingScene().ShadeTableSrv();
			ptInputs.shadeTableOffset = scene->GetRayTracingScene().ShadeTableOffsetBytes();
			ptInputs.skyCubeSrv = lightInputs.skyLightReady ? lightInputs.skyLight->SourceCubemapSrv() : rhi::InvalidBindlessIndex;
			ptInputs.materials = &scene->GetMaterialSystem();
			ptInputs.directionalLights = lightInputs.directionalLights;
			ptInputs.pointLights = lightInputs.pointLights;
			ptInputs.spotLights = lightInputs.spotLights;
			ptInputs.subsurfaceProfileSrv = scene->GetSubsurfaceProfiles().SrvIndex();
			// RT の消費者ゲートで開けた直後などは面の焼きが追いついていない = その間の結果を蓄積に残さない。
			ptInputs.provisionalScene = scene->GetRayTracingScene().SurfacesPending();
			ptInputs.surfaceSettleSerial = scene->GetRayTracingScene().SurfaceSettleSerial(); // 上限の後に焼き上がったときもやり直す
			frame.blackboard.Get<FrameSceneColor>().color = pass.AddPass(frame.graph, ptInputs, frame.view, ptSettings);
		}
		frame.blackboard.Get<FrameSceneColor>().pathTraced = pathTracerActive;
	}

	void AddEffectSimulation(RenderFrame& frame, rhi::Device& device)
	{
		if (frame.scene == nullptr)
		{
			return;
		}
		EffectFeature& effects{ frame.scene->GetEffectFeature() };
		const TranslucentLightingInputs lighting{ GatherTranslucentLightingInputs(frame) };
		effects.AddSimulationPasses(frame.graph, frame.view, frame.blackboard.Get<FrameSceneColor>().depth, frame.frameIndex, &lighting);

		// 水面変位パーティクル(River.md §11): シミュレーションの直後に、カメラ中心の窓へ描く。水はこのステップより前に
		// 描き終えている = 次のフレームの水が読む(窓も一緒に渡すので 1 フレーム遅れでも位置はずれない)。
		RiverFeature& river{ frame.scene->GetRiverFeature() };
		if (!river.IsEmpty() && river.IsEnabled() && effects.HasWaterDisplacement())
		{
			const Vector3f camera{ frame.view.CameraPosition() };
			const WaterDisplacementWindow window{ WaterDisplacementWindow::Around(camera.GetX(), camera.GetZ()) };
			const rhi::TextureHandle texture{ river.AcquireDisplacementTarget() };
			if (texture.IsValid())
			{
				constexpr rhi::PipelineAccess kReadByWater{ rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvNonPixel };
				const RGTextureHandle target{ frame.graph.ImportTexture(u8"WaterDisplacement", texture, device.GetTextureDesc(texture),
					river.DisplacementAccess(), kReadByWater) };
				river.DisplacementAccess() = kReadByWater;
				effects.AddWaterDisplacementPass(frame.graph, target, window);
				river.SetDisplacementWindow(window, true);
			}
		}
		else
		{
			river.SetDisplacementWindow(WaterDisplacementWindow{}, false);
		}

		// スプライトの色は表示基準 = 露出で割り戻す。自動露出は後段の AddExposure が進めるので、ここでは常駐の
		// 状態バッファの SRV を渡すだけ(= 1 フレーム前の値。DebugSpheres と同じ)。Manual view はその設定値。
		const ExposureParams& exposureSettings{ PostProcessOf(frame.view).Get<ExposureParams>() };
		const float manualExposure{ exposureSettings.mode == ExposureMode::Manual ? exposureSettings.ManualExposure() : 1.0f };
		const uint32_t exposureStateSrv{ frame.state.autoExposure.exposure.IsValid()
			? device.GetSrvIndex(frame.state.autoExposure.exposure) : rhi::InvalidBindlessIndex };
		effects.SetViewExposure(frame.view.ViewId(), exposureStateSrv, manualExposure);
	}

	RGTextureHandle AddTranslucency(RenderFrame& frame, TranslucentPass& pass)
	{
		const FrameDrawLists& drawLists{ frame.blackboard.Get<FrameDrawLists>() };
		// PT 有効時はスキップ(PT が全経路を描く。ラスタの半透明を上乗せすると二重になる)。
		if (frame.blackboard.Get<FrameSceneColor>().pathTraced || (drawLists.translucent.empty() && drawLists.translucentAfterDof.empty()))
		{
			return {};
		}
		// ライティングを受ける粒の照明資源(無ければ無効 index のまま = 太陽 / 影 / ライトの項が落ちる)。
		const TranslucentLightingInputs lighting{ GatherTranslucentLightingInputs(frame) };
		const RGTextureHandle sceneColorIn{ frame.blackboard.Get<FrameSceneColor>().color };
		const RGTextureHandle sceneDepth{ frame.blackboard.Get<FrameSceneColor>().depth };
		if (!drawLists.translucent.empty())
		{
			frame.blackboard.Get<FrameSceneColor>().color = pass.AddPass(frame.graph, sceneColorIn, sceneDepth, frame.view, drawLists.translucent, lighting);
		}
		// DOF 後に合成する半透明は別の層へ(同じ位置・同じ照明資源。合成は PostProcess が DOF / MB の後に行う)。
		if (!drawLists.translucentAfterDof.empty())
		{
			return pass.AddSeparateLayerPass(frame.graph, sceneDepth, frame.view, drawLists.translucentAfterDof, lighting);
		}
		return {};
	}
}
