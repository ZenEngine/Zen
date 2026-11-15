#include "PipelineSteps.h"
#include "PipelineCommon.h"
#include "FrameBlackboardTypes.h"

#include "../Common/HzbPass.h"
#include "../Debug/DebugViewPass.h"
#include "../Post/AutoExposurePass.h"
#include "../Post/FxaaPass.h"
#include "../Post/LocalExposurePass.h"
#include "../Post/ResamplePass.h"
#include "../Post/TaaPass.h"
#include "../Post/TemporalAntiAliasingPass.h"
#include "../Post/TonemapPass.h"
#include "../Post/VelocityPass.h"
#include "../VisBuffer/MeshletScene.h"

#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainRenderResource.h> // kTerrainRenderWorldDataSlotCount
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/TemporalJitter.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	namespace
	{
		CVarInt GCVarTaaMethod(u8"r.TAA.Method", 1,
			u8"TAA の resolve: 0 = 従来(1 パス・固定の混合率)/ 1 = 既定(ディスオクルージョン・蓄積カウンタ・RCAS。Docs/Design/TemporalAntiAliasing.md)");
		CVarFloat GCVarTaaSharpness(u8"r.TAA.Sharpness", 0.25f,
			u8"TAA の後のシャープン(RCAS)の強さ 0..1。0 = 積まない(r.TAA.Method 1 のみ)");

		// 出力のディザ(Docs/Design/HdrOutput.md §12)。SDR の finalColor へ丸める直前に、符号化後の空間で ±1 段の三角分布を足す。
		CVarInt GCVarOutputDither(u8"r.Output.Dither", 1,
			u8"SDR 出力のディザ: 0 = 無し / 1 = ブルーノイズの三角分布 ±1 段(1 段 = 出力の bit 数。8 bit = 1/255・10 bit = 1/1023)");
		// 既定は固定の模様(止まった画面は前後のフレームで同じ画 = フレーム間の比較・撮影の道具の前提を崩さない)。ずらすかは実機で見て決める。
		CVarBool GCVarOutputDitherAnimate(u8"r.Output.Dither.Animate", false,
			u8"ディザの模様をフレーム番号でずらす(既定 false = 固定の模様。どちらでも同じフレームは同じ画)");

		CVarInt GCVarTerrainWorldDataView(u8"r.Terrain.WorldDataView", 10,
			u8"表示モード Terrain WorldData(38)で重ねる WorldData 層のスロット: 0 Height 1 Slope 2 Curvature 3 MaterialId 4 Flow 5 Occlusion 6 DistWater 7 DistRoad 8 DistObject 9 Occupancy 10-13 Paint0..3 14 BiomeId 15 BiomeWeight 16 Relief 17 SunExposure");

		/** プロセス内で単調増加する実時間(秒)。自動露出の適応は実時間で進む(一時停止中も止めない = PlayPause.md §3.3)。 */
		[[nodiscard]] double RealTimeSeconds()
		{
			static const PlatformInstant origin{ PlatformInstant::Now() };
			return origin.ElapsedAsSeconds();
		}
	}

	TemporalViewSetup ResolveTaaViewSetup(const TemporalViewSetupRequest& request) noexcept
	{
		TemporalViewSetup result{};
		result.renderScale = request.requestedRenderScale; // 内部解像度は r.RenderScale のまま(TAA は等倍蓄積)
		// ここは view を持たない。per-view の AA フラグは呼び出し元(RenderPipeline::ResolveTemporalViewSetup)が先に見て
		// 早期 return するので、ここはグローバルの r.AA だけを見る。
		if (GetAaMode() != AaMode::Taa)
		{
			return result; // Off / FXAA / External: ジッタ無し
		}
		const TemporalJitterPixels jitter{ HaltonJitterPixels(request.frameIndex, 8) };
		result.active = true;
		result.pixelX = jitter.x;
		result.pixelY = jitter.y;
		return result;
	}

	void AddTaa(RenderFrame& frame, TaaPass& legacyPass, TemporalAntiAliasingPass& pass, VelocityPass& velocityPass)
	{
		// パストレーサ有効時はスキップ(蓄積が AA を担う。ResolveTemporalViewSetup 側もジッタ注入を止める)。
		if (frame.blackboard.Get<FrameSceneColor>().pathTraced || EffectiveAaMode(frame.view) != AaMode::Taa)
		{
			return;
		}
		const RGTextureHandle sceneColor{ frame.blackboard.Get<FrameSceneColor>().color };
		const RGTextureHandle sceneDepth{ frame.blackboard.Get<FrameSceneColor>().depth };
		// velocity は AddVelocity(G-Buffer の直後)が作成済み。未作成(パストレーサの見込みが外れたフレーム等)ならここで作る。
		if (!frame.blackboard.Get<FrameVelocity>().texture.IsValid())
		{
			const MeshletVelocityDraw& meshletDraw{ frame.blackboard.Get<FrameMeshletCull>().velocityDraw };
			frame.blackboard.Get<FrameVelocity>().texture = velocityPass.AddPass(frame.graph, sceneDepth, frame.blackboard.Get<FrameDrawLists>().velocity, frame.view,
				meshletDraw.capacity > 0 ? &meshletDraw : nullptr);
		}
		// 雲合成後の HDR へ履歴を蓄積(トーンマップ前 = 線形色で蓄積が正道)。ジッタの注入と PerView(prevViewProj/jitter)は
		// ViewportRenderer の責務(ここは消費のみ)。
		if (GCVarTaaMethod.Get() == 0)
		{
			frame.blackboard.Get<FrameSceneColor>().color = legacyPass.AddPass(frame.graph, sceneColor, sceneDepth, frame.blackboard.Get<FrameVelocity>().texture, frame.view,
				frame.state.taaHistory, TaaSettings{});
			return;
		}
		TemporalAntiAliasingInputs inputs{};
		inputs.sceneColor = sceneColor;
		inputs.sceneDepth = sceneDepth;
		inputs.velocity = frame.blackboard.Get<FrameVelocity>().texture;
		TemporalAntiAliasingSettings settings{};
		settings.sharpness = GCVarTaaSharpness.Get();
		frame.blackboard.Get<FrameSceneColor>().color = pass.AddPasses(frame.graph, inputs, frame.view, frame.state.taaHistory,
			frame.state.taaAccumulationHistory, settings);
	}

	FrameExposure AddExposure(RenderFrame& frame, AutoExposurePass& pass, const RGTextureHandle preBloomSceneColor)
	{
		// 露出は ExposureParams の 1 グループ。値は解決済み(r.AutoExposure=0 の Manual 強制 / r.AutoExposure.Compensation の
		// 加算も同期点で適用済み = ApplyDevelopmentPostProcessOverrides)。ここは CVar を見ない。
		FrameExposure result{};
		const ExposureParams& exposure{ PostProcessOf(frame.view).Get<ExposureParams>() };
		if (exposure.mode == ExposureMode::Manual)
		{
			// 物理 EV100 + 補正 → 自動露出と同じ変換(計測空間 → ExposureFromEv100)= Auto/Manual が一致する。
			result.manualExposure = exposure.ManualExposure();
			return result;
		}
		// カメラカット/シーン差し替え(履歴世代の変化)では適応をやり直す(色履歴と同じ世代で一括無効化)。
		frame.state.ResetAutoExposureIfEpochChanged(frame.view.TemporalEpoch());
		// 測光は Bloom 合成前の HDR(ブルームは輝点周辺に偏るので、合成後を測ると露出とブルーム量が相互依存して揺れる)。
		// 無い分岐(バッファ可視化 = ポストを積まないモード)は sceneColor を測る。
		const RGTextureHandle meteringColor{ preBloomSceneColor.IsValid() ? preBloomSceneColor : frame.blackboard.Get<FrameSceneColor>().color };
		result.autoState = pass.AddPasses(frame.graph, meteringColor, frame.state.autoExposure, exposure,
			RealTimeSeconds()); // 適応の経過時間 = 実時間の差(一時停止中も撮影の待ち合わせ中も進む)
		return result;
	}

	FrameLocalExposure AddLocalExposure(RenderFrame& frame, LocalExposurePass& pass, const FrameExposure& exposure,
		const RGTextureHandle preBloomSceneColor)
	{
		// 値は解決済み(r.LocalExposure も同期点で畳み込み済み = ApplyDevelopmentPostProcessOverrides)。範囲と有限値はここで保証する。
		const PostProcessSnapshot& postProcess{ PostProcessOf(frame.view) };
		const LocalExposureParams params{ postProcess.Get<LocalExposureParams>().Sanitized() };
		if (!params.IsActive() || !frame.view.Settings().IsShown(ShowFlags::PostProcessing) || GCVarGiShowProbes.Get() != 0)
		{
			return {}; // 無効 = Tonemap は従来どおり(追加の読みもしない)
		}
		const ExposureParams& exposureParams{ postProcess.Get<ExposureParams>() };
		// 測光と同じ色(Bloom 合成前)からグリッドを作る。適用側(Tonemap)は Bloom 後の色を読むが、ガイドは log 輝度なので
		// 低強度のブルームの差は格子の補間に埋もれる。
		const RGTextureHandle sceneColor{ preBloomSceneColor.IsValid() ? preBloomSceneColor : frame.blackboard.Get<FrameSceneColor>().color };

		LocalExposureGridInputs inputs{};
		inputs.sceneColor = sceneColor;
		inputs.exposureState = exposure.autoState;
		inputs.manualExposure = exposure.manualExposure;
		inputs.middleGray = exposureParams.middleGray;
		inputs.compensationEV = exposureParams.compensationEV;
		const LocalExposureGrid grid{ pass.AddPasses(frame.graph, inputs) };

		const rhi::TextureDesc& sceneColorDesc{ frame.graph.GetTextureDesc(sceneColor) };
		FrameLocalExposure result{};
		result.grid = grid.grid;
		result.gridWidth = grid.gridWidth;
		result.gridHeight = grid.gridHeight;
		result.sourceWidth = sceneColorDesc.width;
		result.sourceHeight = sceneColorDesc.height;
		result.middleGray = exposureParams.middleGray;
		result.compensationEV = exposureParams.compensationEV;
		result.strength = params.strength;
		result.shadowContrast = params.shadowContrast;
		result.highlightContrast = params.highlightContrast;
		result.maxBrightenEV = params.maxBrightenEV;
		result.maxDarkenEV = params.maxDarkenEV;
		result.softMix = params.softMix;
		result.debugMode = static_cast<uint32_t>(GCVarLocalExposureDebugView.Get());
		return result;
	}

	FrameOutputColor AddUpscale(RenderFrame& frame, ResamplePass& pass, const RGTextureHandle upscaledColor)
	{
		const uint32_t width{ frame.outputWidth };
		const uint32_t height{ frame.outputHeight };
		FrameOutputColor output{};
		output.color = frame.blackboard.Get<FrameSceneColor>().color;
		output.depth = frame.blackboard.Get<FrameSceneColor>().depth;
		if (frame.width != width || frame.height != height)
		{
			// アップスケーラの出力(出力解像度の色)があればそれ、無ければバイリニア。深度は常にポイントで出力解像度へ。
			output.color = upscaledColor.IsValid()
				? upscaledColor
				: pass.AddColorPass(frame.graph, output.color, frame.graph.GetTextureDesc(output.color).format, width, height);
			output.depth = pass.AddDepthPass(frame.graph, output.depth, width, height);
		}
		// 内部 == 出力: ハンドルをそのまま渡す(コピー無し)。後段は解像度で分岐しない。
		return output;
	}

	void AddDebugView(RenderFrame& frame, DebugViewPass& pass, HzbPass& hzbPass, const DebugViewSources& sources)
	{
		RenderGraph& graph{ frame.graph };
		const RenderScene* const scene{ frame.scene };
		RenderView& view{ frame.view };
		MeshletScene* const meshletScene{ frame.meshletScene };
		const FrameGBuffer& gbufferData{ frame.blackboard.Get<FrameGBuffer>() };
		const GBufferOutput& gbuffer{ gbufferData.textures };
		const FrameMeshletCull& meshletCullData{ frame.blackboard.Get<FrameMeshletCull>() };
		const MeshletCullOutputs& meshletCull{ meshletCullData.cull };

		// 寄与しないパス(ライティング/スカイ/トーンマップ等)は RenderGraph の参照カウントで自動カリングされる。
		// 表示の真実は **per-view** の ViewMode(ViewportContext 所有→view へ毎フレームコピー)ただ一つ。
		// どの viewport(メイン/プレビュー/サムネイル)も自分の設定にだけ従う。
		const int32_t debugViewValue{ DebugViewValueFromViewMode(view.Settings().viewMode) };
		if (debugViewValue <= static_cast<int32_t>(DebugViewMode::None) || debugViewValue >= static_cast<int32_t>(DebugViewMode::Count))
		{
			return; // 可視化なし(finalColor は無効のまま = Render が sceneColor を返す)
		}
		const DebugViewMode debugMode{ static_cast<DebugViewMode>(debugViewValue) };
		// 深度線形化用の near は射影行列(PerspectiveInfiniteReverseRh)の列3 z 成分。
		const float nearPlane{ view.ViewToClip().GetColumn(3).GetZ() };
		DebugViewInputs inputs{};
		// 地形 WorldData ビュー(38): 最初の地形の層を r.Terrain.WorldDataView のスロットで表示する。
		if (scene != nullptr && debugMode == DebugViewMode::TerrainWorldData)
		{
			inputs.terrainWorldData = scene->GetTerrainFeature().FirstWorldData();
			inputs.terrainWorldDataSlot = static_cast<uint32_t>(std::clamp(GCVarTerrainWorldDataView.Get(), 0, static_cast<int32_t>(kTerrainRenderWorldDataSlotCount) - 1));
		}
		inputs.albedo = gbuffer.baseColor;
		inputs.normal = gbuffer.normal;
		inputs.rm = gbuffer.rm;
		inputs.emissive = gbuffer.emissive; // G-Buffer3(Emissive / MaterialAo モード)
		inputs.depth = frame.blackboard.Get<FrameSceneColor>().depth;
		inputs.ssao = sources.ssao;
		inputs.sceneColorHdr = frame.blackboard.Get<FrameSceneColor>().color;
		// RT 検証(8-10)/アンビエント SH(11)用のグラフ外リソース。RT シーン未構築は invalid のまま
		// (シェーダが暗い赤で明示)。ambientSh は baked 差し替え後の最終値(=ライティングと同じもの)。
		// RT 検証は TLAS の読み手: 需要を出す(RT の消費者ゲートは view より前に判定するので次のフレームから作られる =
		// 切り替えた最初のフレームだけ「RT シーン未構築」の表示。Docs/Design/RayTracing.md §1.1)。
		if (scene != nullptr && DebugViewModeUsesRayTracing(debugMode))
		{
			scene->GetRayTracingScene().NoteViewDemand();
		}
		if (scene != nullptr && scene->GetRayTracingScene().IsReady())
		{
			inputs.tlasSrv = scene->GetRayTracingScene().TlasSrv();
			inputs.shadeTableSrv = scene->GetRayTracingScene().ShadeTableSrv();
			inputs.shadeTableOffset = scene->GetRayTracingScene().ShadeTableOffsetBytes();
		}
		inputs.ambientShSrv = frame.blackboard.Get<FrameLightInputs>().skyIrradianceShSrv;
		// シェーディング内訳ビュー(20-28)の入力。無効 = その段が走っていない(シェーダがマゼンタで明示)。
		// 読まないモードでは上流パスが参照カウントでカリングされる(コストゼロ)。
		inputs.velocity = frame.blackboard.Get<FrameVelocity>().texture;
		inputs.ssr = sources.ssr;
		inputs.sssDiffuse = sources.sssDiffuse;
		inputs.fogVolumeSrv = sources.fogVolume.integratedSrv;
		inputs.fogMaxDistance = sources.fogVolume.maxDistance;
		if (const ClusteredLightGrid& clusterGrid{ frame.blackboard.Get<ClusteredLightGrid>() }; clusterGrid.valid)
		{
			inputs.clusterLightCount = clusterGrid.lightCountBuffer;
			inputs.clusterGrid.gridX = clusterGrid.gridX;
			inputs.clusterGrid.gridY = clusterGrid.gridY;
			inputs.clusterGrid.gridZ = clusterGrid.gridZ;
			inputs.clusterGrid.tileSizePx = clusterGrid.tileSizePx;
			inputs.clusterGrid.maxLightsPerCluster = clusterGrid.maxLightsPerCluster;
			inputs.clusterGrid.zNear = clusterGrid.zNear;
			inputs.clusterGrid.zFar = clusterGrid.zFar;
		}
		// Hi-Z モード(12)は深度ピラミッドを SPD で生成して可視化する。他モードでは生成しない
		//(= コストゼロ)。r.Hzb.Mip で表示レベルを選ぶ。
		if (debugMode == DebugViewMode::Hzb)
		{
			// 二相化が走ったフレームは **相1 Hi-Z(hzb1)そのもの**を表示して中身を検証する
			// (相2 のオクルージョン入力。ここが garbage なら過剰カリングの直接の証拠)。それ以外は
			// シーン深度から新規生成(従来どおり)。
			if (gbufferData.phase1HzbTexture.IsValid())
			{
				inputs.hzb = gbufferData.phase1HzbTexture;
				inputs.hzbMip = static_cast<uint32_t>(
					std::clamp(GCVarHzbMip.Get(), 0, static_cast<int32_t>(gbufferData.phase1HzbMips) - 1));
			}
			else
			{
				const HzbResult hzb{ hzbPass.AddPass(graph, frame.blackboard.Get<FrameSceneColor>().depth, frame.width, frame.height) };
				inputs.hzb = hzb.texture;
				inputs.hzbMip = static_cast<uint32_t>(
					std::clamp(GCVarHzbMip.Get(), 0, static_cast<int32_t>(hzb.mipLevels) - 1));
			}
		}
		// メッシュレット可視化(13)。r.VisBuffer 0 や「メッシュレット対応インスタンス 0」のときは
		// 無効ハンドルのまま渡す(シェーダが暗いマゼンタで「経路に入っていない」ことを明示する)。
		inputs.visBuffer = gbufferData.visBufferTexture;
		inputs.meshletCounters = meshletCull.counters;
		inputs.meshletDispatchArgs = meshletCull.meshDispatchArgs;
		inputs.meshletVisibleList = meshletCull.visibleList;
		if (GCVarVisBufferOcclusionDebug.Get() != 0) { inputs.meshletOccludedFlags = meshletCull.occludedFlags; }
		inputs.meshletSlotClass = meshletCull.slotClass; // hybrid のときだけ有効
		inputs.swRasterAll = meshletCullData.swRasterAll;
		inputs.overdraw = gbufferData.overdrawBuffer;           // Overdraw モードのときだけラスタが計上している
		if (meshletScene != nullptr && meshletScene->InstanceCount() > 0)
		{
			inputs.meshletInstancesSrv = meshletScene->InstancesSrv();
			inputs.meshletMeshesSrv = meshletScene->MeshesSrv();
			// アセット同定ビュー(29-32): スロットテーブル(paramOffset / bucketIndex)とバケット別
			// マテリアル情報。どちらも MeshletScene 所有の永続データで、描画は 1 バイトも読まない。
			inputs.meshletSlotsSrv = meshletScene->SlotsSrv();
			inputs.meshletSlotTexturesSrv = meshletScene->SlotTexturesSrv(); // TextureStreaming ビュー(先頭テクスチャ)
			const Span<const uint32_t> bucketInfo{ meshletScene->BucketMaterialInfo() };
			inputs.bucketMaterialInfo = bucketInfo.empty() ? nullptr : bucketInfo.data();
			inputs.bucketCount = static_cast<uint32_t>(bucketInfo.size());
		}
		// TexelDensity のテクスチャ実寸読み(既定レイアウトのバケットのみ)と RT 系(ヒットのベースカラー・マスクの所在)。
		// そのモードのときだけ追跡ハンドルを取る(他モードで graph へ無用な import を足さない)。scene が無い
		// プレビュー/サムネイル view では無効のまま = 参照辺長で代用する / RT は灰・不透明。
		if ((debugMode == DebugViewMode::TexelDensity || debugMode == DebugViewMode::RtAlbedo
			|| debugMode == DebugViewMode::RtNormal || debugMode == DebugViewMode::RtInstance) && scene != nullptr)
		{
			inputs.materials = scene->GetMaterialSystem().GraphRef(graph);
		}
		// 露出を掛けて表示するモード(HDR シーンカラー / アンビエント SH 等)は通常描画と同じ露出(AddExposure の結果)を読む
		// = Auto/Manual の解釈がトーンマップと一致する。他モードは露出 1(状態バッファも渡さない)。
		float manualExposure{ 1.0f };
		if (debugMode == DebugViewMode::SceneColorHdr || debugMode == DebugViewMode::AmbientSh
			|| debugMode == DebugViewMode::Luminance || debugMode == DebugViewMode::NumericCheck
			|| debugMode == DebugViewMode::Ssr || debugMode == DebugViewMode::VolumetricFog
			|| debugMode == DebugViewMode::SssDiffuse)
		{
			inputs.autoExposureState = sources.exposure.autoState;
			manualExposure = sources.exposure.manualExposure;
		}
		// 選択アウトライン / ギズモ / 軸ナビは EditorHud が全分岐共通で finalColor へ乗せる。
		frame.blackboard.Create<FrameFinalOutput>().color = pass.AddPass(graph, inputs, frame.width, frame.height, debugMode, manualExposure,
			nearPlane, view);
	}

	void AddTonemap(RenderFrame& frame, TonemapPass& pass, const FrameOutputColor& outputColor, const FrameExposure& exposure,
		const FrameLocalExposure& localExposure)
	{
		FrameFinalOutput& finalOutput{ frame.blackboard.Create<FrameFinalOutput>() };
		RenderGraph& graph{ frame.graph };
		const uint32_t width{ frame.outputWidth };
		const uint32_t height{ frame.outputHeight };
		// ローカル露出は有効なときだけ渡す(無効 = 従来どおり)。
		const FrameLocalExposure* const localExposureOrNull{ localExposure.IsValid() ? &localExposure : nullptr };
		// トーンマップ直前の見た目(グレード・ビネット・色収差)= view の解決済みポストプロセス(Docs/Design/ColorGrading.md)。
		const PostProcessSnapshot& postProcess{ PostProcessOf(frame.view) };
		TonemapLook look{};
		look.grading = postProcess.Get<ColorGradingParams>();
		look.vignette = postProcess.Get<VignetteParams>();
		look.chromaticAberration = postProcess.Get<ChromaticAberrationParams>();

		const DisplayOutput& display{ frame.view.GetDisplayOutput() };
		if (!display.IsHdr())
		{
			// SDR 表示: sRGB の LDR(α 未使用)= finalColor。形式は表示先の bit 数(8 / 10。LdrOutputFormat)。
			// 出力のディザ(HdrOutput.md §12): 最後の量子化(finalColor の bit 数)の直前に掛ける。模様はフレーム番号から。
			OutputDitherSettings dither{};
			dither.enabled = GCVarOutputDither.Get() != 0;
			dither.animate = GCVarOutputDitherAnimate.Get();
			dither.frameIndex = frame.view.FrameIndex();
			finalOutput.color = pass.AddPass(graph, outputColor.color, width, height, exposure.autoState, exposure.manualExposure,
				frame.view.Settings().screenFade, localExposureOrNull, look, LdrOutputFormat(display), dither);
			return;
		}
		// HDR 表示(HdrOutput.md §3): シーン = 表示リニア(hdrOutputColor)、finalColor = その上に重ねる SDR の層(透明でクリア)。
		finalOutput.hdrColor = pass.AddPassHdr(graph, outputColor.color, width, height, exposure.autoState,
			exposure.manualExposure, frame.view.Settings().screenFade, display.peakNits, localExposureOrNull, look);
		finalOutput.color = TonemapPass::AddTransparentOverlayLayer(graph, width, height);
	}

	void AddFxaa(RenderFrame& frame, FxaaPass& pass)
	{
		if (EffectiveAaMode(frame.view) != AaMode::Fxaa)
		{
			return;
		}
		// HDR 表示ではシーンは hdrOutputColor にある(finalColor はまだ透明な層)= そちらへ掛ける(HdrOutput.md §5)。
		if (frame.blackboard.Get<FrameFinalOutput>().hdrColor.IsValid())
		{
			frame.blackboard.Get<FrameFinalOutput>().hdrColor = pass.AddPassHdr(frame.graph, frame.blackboard.Get<FrameFinalOutput>().hdrColor, frame.outputWidth, frame.outputHeight,
				frame.view.GetDisplayOutput().paperWhiteNits);
			return;
		}
		// finalColor は出力解像度(Tonemap が outputColor から作る)。
		frame.blackboard.Get<FrameFinalOutput>().color = pass.AddPass(frame.graph, frame.blackboard.Get<FrameFinalOutput>().color, frame.outputWidth, frame.outputHeight);
	}
}
