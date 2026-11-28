#pragma once
// パイプラインの**ステップ**(RenderPipeline::Render が順に呼ぶ「つなぎ」)のうち、状態を持たない自由関数。
//
// ステップ = パス(XxxPass。PSO と永続リソースの所有者。パイプラインを知らない)を、このフレームの入力に結び付けて
// グラフへ積むもの。持ち物(複数のパス・view 依存の状態)が要るステップだけクラス(Pipeline/Renderers の XxxRenderer)。
//  - 多くの段が読む共通の値(G-Buffer・sceneColor / sceneDepth・velocity・ライト / 影 等)は frame.blackboard を型で引いて読み書きする。
//  - 作ってすぐ隣が使う値(SSAO・SSR・露出・出力解像度の色 等)は引数と戻り値で渡す = Render を読めば流れが分かる。
// 設計の根拠: Docs/Design/RenderPipeline.md §1。
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderer/Upscale/TemporalUpscaler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>

namespace zen
{
	class AutoExposurePass;
	class DebugViewPass;
	class DecalPass;
	class FxaaPass;
	class HairDensityPass;
	class HairSunShadowPass;
	class HzbPass;
	class LocalExposurePass;
	class MeshletCullPass;
	class CircularOccluderAoPass;
	class MeshletShadowPass;
	class MeshletStats;
	class PathTracerPass;
	class PickingPass;
	class ReflectionsPass;
	class ResamplePass;
	class SSAOPass;
	class SsrPass;
	class SubsurfaceScatteringPass;
	class TaaPass;
	class TemporalAntiAliasingPass;
	class TonemapPass;
	class TranslucentPass;
	class VelocityPass;
	class VolumetricFogPass;
	class WireframePass;

	// ============================================================================================
	// シーンとビューの準備・収集(PipelineStepsCollect.cpp)
	// ============================================================================================

	/** scene につきエンジンフレーム 1 回: マテリアルバッファの転送・肌プロファイルの表・コンピュートスキニング(view 非依存の更新)。 */
	void PrepareSceneResources(RenderScenePrepareContext& ctx);

	/** view ごと: 太陽方向の大気透過率(→ FrameSunTransmittance)と、地形 LOD 等のカメラ依存の feature 更新。 */
	void PrepareViewFeatures(RenderFrame& frame);

	/**
	* view の draw list を集める → FrameDrawLists / FrameMeshletShadow。
	* メッシュレット経路のシーン更新とカリングの準備に GBuffer / Shadow が持つパスを借りる。ピック要求(frame.state.picking)が。
	*/
	void CollectDrawLists(RenderFrame& frame, MeshletCullPass& meshletCull, MeshletShadowPass& meshletShadow,
		MeshletStats& meshletStats);

	// ============================================================================================
	// G-Buffer 周り(PipelineStepsGeometry.cpp)
	// ============================================================================================

	/**
	* ワイヤフレーム表示: 線描画でパイプラインを丸ごと置き換える → FrameFinalOutput::color。
	* picking があれば、線そのものに当てるピックパスも積む(null = ゲーム view)。
	*/
	void AddWireframe(RenderFrame& frame, WireframePass& pass, const PickingPass* picking);
	/**
	* GPU ピッキング(要求 = frame.state.picking があるフレームだけ。ID パス + 抽出 + readback)。シーン深度に depth EQUAL で
	* 描くので G-Buffer の後。エディタの view だけ(ゲーム view はパスを持たない)。
	*/
	void AddPicking(RenderFrame& frame, const PickingPass& pass);

	/**
	* デカールを G-Buffer へ合成する(FrameGBuffer を書き足す)。G-Buffer 生成直後 = まだ誰も色を読んでいない区間。
	* 法線を書き換えるので SSAO より前。可視デカール 0 個は内部で no-op。
	*/
	void AddDecals(RenderFrame& frame, DecalPass& pass);

	/**
	* Velocity(RG16F・UV 差 cur−prev): 動的メッシュ + メッシュレット経路を G-Buffer の深度に depth EQUAL で描く → FrameVelocity。
	* 消費者(TAA / 外部 AA・水・モーションブラー・SSR / 反射・Velocity 表示)が居るフレームだけ積む。
	* pathTracerWouldOverride = パストレーサがこのフレームを置き換える見込み(消費者が居ないので積まない)。
	*/
	void AddVelocity(RenderFrame& frame, VelocityPass& pass, bool pathTracerWouldOverride);

	/**
	* SSAO: 深度 + 法線から AO term(R8_Uint、255 = 遮蔽なし)。r.SSAO.Quality 0 / 正射影ビューでは積まず無効ハンドルを返す
	* (ライティングは無効を AO = 1 として扱う)。手法は r.SSAO.Method で選ぶ(0 = GTAO = gtaoPass、1 = 円形遮蔽物のレイトレース =
	* occluderPass)。どちらも出力の契約は同じなので、後段(ライティング・デバッグ表示)は手法を知らない。
	*/
	[[nodiscard]] RGTextureHandle AddSsao(RenderFrame& frame, SSAOPass& gtaoPass, CircularOccluderAoPass& occluderPass);

	// ============================================================================================
	// ライティングの入力と後処理(PipelineStepsLighting.cpp)
	// ============================================================================================

	/**
	* 環境の維持(PipelineStepsEnvironment.cpp): SDSM の CPU 深度リダクション、スカイライト(IBL)の焼き込み、ReflectionProbe の
	* one-shot キャプチャ(G-Buffer + ライティング + 大気のミニパイプライン)。シャドウの後に置く。
	* lightingPipeline = ライティング PSO(キャプチャのミニライティングが同じ PSO を使う)。キャプチャ面の遠平面は
	* スカイライトのキューブで補う(大気散乱のパスは呼ばない)。
	*/
	void AddEnvironmentCapture(RenderFrame& frame, rhi::Device& device, rhi::PipelineHandle lightingPipeline);

	/**
	* scene につきエンジンフレーム 1 回(PipelineStepsRayTracing.cpp): RT シーン(BLAS / TLAS・ヒット面の焼き)の更新と、
	* プローブボリューム GI のベイクの駆動。どちらも view ではなく scene の仕事で、結果は scene が持つ。
	*/
	void PrepareRayTracingScene(RenderScenePrepareContext& ctx, rhi::Device& device);
	/** 焼いたプローブボリュームを FrameProbeVolume へ置く(ライティング / フォグ / デバッグ球が読む)。 */
	void ResolveProbeVolume(RenderFrame& frame);

	/**
	* 髪の太陽の影(PipelineStepsHairShadow.cpp。StrandHair.md §6.3): インスタンスごとに最前面の深度 + 4 層の不透明度を作る
	* → FrameHairShadowMaps(import したグルームのバッファも載せる = HairRenderer が同じハンドルを使う)。
	*/
	void AddHairShadows(RenderFrame& frame, rhi::Device& device, HairSunShadowPass& pass, HairDensityPass& densityPass);

	/** ライト / IBL の入力を scene の feature から解決する(scene 無し = 件数 0)。Environment の後 = 焼き直した IBL を読む。 */
	[[nodiscard]] FrameLightInputs ResolveLightInputs(const RenderScene* scene);

	/** r.Reflections.Mode の値(Docs/Design/RayTracedReflectionsImplementationPlan.md D1)。 */
	enum class ReflectionsMode : uint8_t
	{
		Legacy = 0,     // 従来の SSR(AddSsr。r.SSR とショーフラグの現行動作)
		ProbesOnly = 1, // 画面 / レイの反射なし(ローカルプローブ → スカイの層だけ)
		SsrOnly = 2,    // 新経路の SSR(未実装 = 従来 SSR へ落とす)
		RtOnly = 3,     // RT だけ
		Hybrid = 4,     // SSR → 外れを RT(未実装 = 従来 SSR へ落とす)
	};

	/** 要求モード(r.Reflections.Mode を 0..4 へ丸めた値)。 */
	[[nodiscard]] ReflectionsMode RequestedReflectionsMode() noexcept;
	/**
	* 要求モードがレイを撃つか(= TLAS の読み手。RT の消費者ゲートが PrepareScene で使う。view より前なので CVar だけで決める)。
	* 未実装で従来 SSR へ落とすモード(Hybrid)は撃たない。Hybrid を実装したらここへ足すこと。
	*/
	[[nodiscard]] bool RequestedReflectionsModeTracesRays() noexcept;
	/**
	* このフレームの実効モード。要求が実行できないとき(未実装・RT 非対応・TLAS 未準備・rtPass が無い = enableSsr false)は
	* Legacy へ落とし、理由を 1 回だけ警告する。
	*/
	[[nodiscard]] ReflectionsMode EffectiveReflectionsMode(const RenderFrame& frame, rhi::Device& device, const ReflectionsPass* rtPass);

	struct SsrResult final
	{
		RGTextureHandle term{};  // rgb = 放射輝度, a = 信頼度。無効 = SSR Off / 履歴未確定
		bool ran{ false };       // このフレームに SSR を積んだ(term が無効でも、AddSsrColorCapture が翌フレーム用の色履歴を取る)
		HistoryTextureHandles colorHistory{}; // ran のとき: 今グラフへ import した色履歴(AddSsrColorCapture が cur へ書く)
	};
	/** 従来の SSR(実効モードが Legacy のときだけ。r.SSR 0 / ショーフラグ Off / 正射影では積まない)。 */
	[[nodiscard]] SsrResult AddSsr(RenderFrame& frame, SsrPass& pass, ReflectionsMode effectiveMode);
	/**
	* SSR の色履歴(翌フレームの反射ソース)を取る。SSR を積んだフレーム(ssr.ran)だけ呼ぶ。位置は TAA 後・**Bloom 前**
	* (Bloom 後だと反射に乗ったブルームが翌フレームの Bloom で再びにじみ、反射面でエネルギーが二重加算される)。
	*/
	void AddSsrColorCapture(RenderFrame& frame, const SsrPass& pass, const SsrResult& ssr);

	/** RT 反射(実効モードが RtOnly のときだけ)。SSR と同じ契約(rgb = プリフィルタ済み放射輝度、a = 信頼度)。 */
	[[nodiscard]] RGTextureHandle AddRtReflections(RenderFrame& frame, ReflectionsPass& pass, ReflectionsMode effectiveMode);

	/**
	* 肌のスクリーンスペース SSS: ライティングが分離した拡散(sssDiffuse)をぼかして FrameSceneColor::color へ加算する。
	* sssDiffuse が無効(r.SSS Off / 正射影 / scene 無し)なら積まない。
	*/
	void AddSubsurface(RenderFrame& frame, SubsurfaceScatteringPass& pass, RGTextureHandle sssDiffuse);

	/**
	* パストレーサがこのフレームを置き換える見込みか(view を組む前・velocity の要否の判定用。RT シーンの準備は見ない)。
	*/
	[[nodiscard]] bool WouldPathTrace(const RenderViewSettings& viewSettings, const PathTracerPass& pass);
	/**
	* リファレンス・パストレーサ(viewport.pathtracer): FrameSceneColor::color をパストレース結果へ差し替え、FrameSceneColor::pathTraced を立てる。
	* 以降の空 / 雲 / 半透明 / TAA は pathTracerActive を見てスキップする(蓄積が AA と GI を担う)。
	*/
	void AddPathTracer(RenderFrame& frame, PathTracerPass& pass);

	/**
	* エフェクトの GPU シミュレーション(深度衝突に最終のシーン深度を使う。描画は半透明が Translucent リストから行う)と、
	* 水面変位パーティクルの描き込み(River.md §11)。device のフレーム番号で 1 フレーム 1 回。
	*/
	void AddEffectSimulation(RenderFrame& frame, rhi::Device& device);

	/**
	* 半透明 forward を FrameSceneColor::color へ合成する。戻り値 = DOF / モーションブラーの後に合成する半透明の層
	* (rgb = premultiplied 色 / a = 透過率。TranslucencyPass.md §10。無ければ無効ハンドル)。
	*/
	[[nodiscard]] RGTextureHandle AddTranslucency(RenderFrame& frame, TranslucentPass& pass);

	// ============================================================================================
	// Volumetric Fog(PipelineStepsVolumetricFog.cpp。froxel 型。Docs/Design/VolumetricFog.md)
	// ============================================================================================

	/** view の準備: 永続の積分済みボリューム(view 状態)を確保して安定 SRV を返す(水が自分の深度でフォグを掛ける)。フォグなしは既定値。 */
	[[nodiscard]] FrameFogVolume PrepareVolumetricFog(RenderFrame& frame, VolumetricFogPass& pass);
	/** 注入 → 散乱(CSM / 雲影 / クラスタライト + 時間再投影)→ 積分 → FrameSceneColor::color へ合成。fogVolume = PrepareVolumetricFog の戻り値。 */
	void AddVolumetricFog(RenderFrame& frame, rhi::Device& device, VolumetricFogPass& pass, const FrameFogVolume& fogVolume);

	// ============================================================================================
	// AA・露出・出力(PipelineStepsOutput.cpp)
	// ============================================================================================

	/** 標準 TAA のジッタ(Halton(2,3) 8 位相・内部解像度比は r.RenderScale のまま)。r.AA が TAA でなければ active=false。 */
	[[nodiscard]] TemporalViewSetup ResolveTaaViewSetup(const TemporalViewSetupRequest& request) noexcept;
	/**
	* 標準 TAA: FrameSceneColor::color へ履歴を蓄積する(トーンマップ前 = 線形色)。velocity が未作成ならここで作る
	* (FrameVelocity を書く)。パストレーサ有効時・r.AA が TAA でないときは積まない。
	*/
	void AddTaa(RenderFrame& frame, TaaPass& legacyPass, TemporalAntiAliasingPass& pass, VelocityPass& velocityPass);

	/**
	* 露出を解く(Main と DebugView の両分岐)。Manual = 固定露出、Auto = 自動露出パスを積む。
	* 測光は preBloom(Bloom 合成前の HDR)があればそれ、無ければ FrameSceneColor::color。
	*/
	[[nodiscard]] FrameExposure AddExposure(RenderFrame& frame, AutoExposurePass& pass, RGTextureHandle preBloomSceneColor);

	/**
	* ローカル露出のグリッドを作る。無効なフレーム(強度 0・中立・ポストプロセス非表示・診断球の表示中)は既定値(IsValid() == false)。
	*/
	[[nodiscard]] FrameLocalExposure AddLocalExposure(RenderFrame& frame, LocalExposurePass& pass, const FrameExposure& exposure,
		RGTextureHandle preBloomSceneColor);

	/**
	* 出力解像度の HDR 色 + 深度を作る。upscaledColor(外部アップスケーラの出力)があればそれ、無ければバイリニア。
	* 内部 == 出力ならハンドルは FrameSceneColor::color / sceneDepth と同一(コピー無し)。
	*/
	[[nodiscard]] FrameOutputColor AddUpscale(RenderFrame& frame, ResamplePass& pass, RGTextureHandle upscaledColor);

	/** バッファ可視化が読む「その段が走っていれば」の中間結果(無効 = シェーダがマゼンタで明示)。 */
	struct DebugViewSources final
	{
		RGTextureHandle ssao{};
		RGTextureHandle ssr{};
		RGTextureHandle sssDiffuse{};
		FrameFogVolume fogVolume{};
		FrameExposure exposure{};
	};
	/** バッファ可視化(ViewMode の可視化値で選んだバッファ)→ FrameFinalOutput::color。hzbPass は Hi-Z 表示モードのときだけ使う。 */
	void AddDebugView(RenderFrame& frame, DebugViewPass& pass, HzbPass& hzbPass, const DebugViewSources& sources);

	/**
	* トーンマップ(ACES 2.0 / GT / UCS)→ FrameFinalOutput::color(HDR 表示では FrameFinalOutput::hdrColor も)。
	* 入力は出力解像度の HDR(outputColor)。localExposure が有効なら画素ごとの EV 補正を掛ける。
	*/
	void AddTonemap(RenderFrame& frame, TonemapPass& pass, const FrameOutputColor& outputColor, const FrameExposure& exposure,
		const FrameLocalExposure& localExposure);

	/** FXAA(r.AA 2 のときだけ。FrameFinalOutput::color、HDR 表示では FrameFinalOutput::hdrColor へ掛ける)。 */
	void AddFxaa(RenderFrame& frame, FxaaPass& pass);
}
