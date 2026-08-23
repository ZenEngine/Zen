#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/ReflectionProbeFeature.h> // ReflectionProbeHandle(キャプチャ対象の指定)
#include <ZnRenderCore/RenderViewSettings.h>   // ViewMode(ジッタ注入の要否判定)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <memory>

namespace zen
{
	class AutoExposurePass;
	class ClusteredLightCulling;
	class DirectionalLightFeature;
	class HistoryDebugPass;
	class MeshletCullPass;
	class VisBufferPass;
	class VisBufferSwRasterPass;
	class VisBufferResolvePass;
	class ReflectionProbeFeature;
	class RenderGraph;
	class RenderScene;
	class RenderView;
	class RenderViewState;
	class PsoCache;
	class ShaderLibrary;
	class DebugDrawPass;
	class DebugViewPass;
	class EditorIconPass;
	class EnvironmentBackgroundPass;
	class DecalPass;
	class FxaaPass;
	class HzbPass;
	class GizmoPass;
	class GridPass;
	class ViewAxesPass;
	class MeshStatsPass;
	class WireframePass;
	class PathTracerPass;
	class PickingPass;
	class ProbeBakePass;
	class SelectionOutlinePass;
	class CascadedShadowRenderer;
	class MeshletShadowPass;
	class LocalShadowRenderer;
	class SkyAtmosphereFeature;
	class SkyLightFeature;
	class SSAOPass;
	class SsrPass;
	struct SsrInputs;
	class BloomPass;
	class TaaPass;
	class TranslucentPass;
	class TonemapPass;
	class VelocityPass;
	class VolumetricCloudsPass;

	/**
	* パイプライン構成(viewport 種別ごとの差分)。既定 = フル(エディタ overlay 込み)。
	* パス実装に実行時分岐を増やさず、**生成時にパス自体を持たない**ことで差を作る。
	*/
	struct RenderPipelineDesc final
	{
		/**
		* エディタ overlay(床グリッド/ギズモ/GPU ピッキング/選択アウトライン)を積むか。
		* false = ゲーム view(該当パスを生成しない。RequestPick/TryConsumePick は no-op になる)。
		*/
		bool editorOverlays{ true };

		/**
		* トランスフォームギズモを積むか(editorOverlays が true のときのみ意味を持つ)。
		* false = ギズモパスを生成しない。ギズモは **グローバルな TransformGizmo**(メインビューポートの
		* 選択)を描くため、アセットプレビュー等「編集操作をしない viewport」は false にして漏れを防ぐ。
		*/
		bool showGizmo{ true };

		/**
		* SSR(Stochastic Screen-Space Reflections)を積むか。false = パスを生成しない。
		* SSR はテンポラル(前フレーム最終 HDR + 履歴)なので、静的なアセットプレビュー等では
		* 収束アーティファクトだけが目立つ。ミス時はプローブ→スカイへフォールバックする層構造なので
		* 切っても絵は破綻しない。
		*/
		bool enableSsr{ true };

		/**
		* グローバルなリファレンス・パストレーサ CVar(r.PathTracer)をこの viewport にも適用するか。
		* r.PathTracer はグローバルスイッチのため、true のままだと有効化時に RT シーンが Ready な
		* 全 viewport(アセットプレビュー窓/サムネイル)まで PT 化して混線する。
		* プレビュー/サムネイルは false にする(viewport 単位の opt-out)。
		* 表示モード(バッファ可視化含む)にこの種の opt-out は無い — per-view の
		* RenderViewSettings.viewMode が唯一の真実で、そもそもグローバル系統が存在しない。
		*/
		bool applyGlobalPathTracer{ true };

		/**
		* 環境(HDR キューブ/大気散乱/雲)を背景として描くか。
		* false = 背景を落ち着いたグレー2色のチェッカーボードに置き換える。
		* IBL は SkyLight がキューブ/スカイから焼いたものがそのまま効く=映り込み・質感は落ちない。
		* サムネイル/アセットプレビューは false にして被写体のシルエットを立てる。
		*/
		bool environmentBackground{ true };
	};

	/**
	* 1 view を描く**パス構成の実行者**(O3DE の RPI RenderPipeline 相当。現状は Deferred 固定:
	* G-Buffer 3 枚 + フルスクリーンライティング)。永続リソースはライティング PSO(DeferredLighting.slang)のみ。
	*
	* <see cref="Render"/> が「準備済みの view(定数 upload 済み)+ scene」を受けて RenderGraph へパス群を積み、
	* 最終 lit color を返す。view の準備(camera → RenderView・per-view 定数)は結線層(RenderViewport)の責務。
	*
	* ライト自体は所有しない: 権威データは World の LightComponent、GPU レコードは
	* PointLightFeature / DirectionalLightFeature が保持・upload し、ライティングパスが
	* それらの BufferSrv/LightCount を pull する。G-Buffer の生成は MeshFeature(geometry)が担う。
	*/
	class ZNRENDERER_API RenderPipeline final
	{
	public:
		RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
			const RenderPipelineDesc& desc = {});
		~RenderPipeline();

		RenderPipeline(const RenderPipeline&) = delete;
		RenderPipeline& operator=(const RenderPipeline&) = delete;

		/**
		* view 1 枚ぶんのパス群(G-Buffer → ライティング)を graph へ積み、最終 lit color を返す。
		* `view` はサイズ・viewProj・per-view 定数(ViewConstants)が設定済みであること。
		* `state` は view(ViewportId)対応のテンポラル状態(RenderSystem::GetOrCreateViewState)。
		* `scene` が null なら空のシーンを描く(クリアのみ)。
		*/
		[[nodiscard]] RGTextureHandle Render(RenderGraph& graph, const RenderScene* scene,
			RenderView& view, RenderViewState& state);

		[[nodiscard]] rhi::PipelineHandle LightingPipeline() const { return _pipeline; }

		/** TAA が有効か(r.TAA)。結線層(ViewportRenderer)がジッタ注入の要否判定に使う。 */
		[[nodiscard]] bool IsTaaEnabled() const;

		/**
		* この表示モードの view にジッタを注入すべきか。TAA 有効でも、最終画像が TAA resolve を
		* 通らないモード(Wireframe = 全パイプライン置換 / バッファ可視化 = G-Buffer 等の生値表示)は
		* false。平均化されないジッタは細線/エッジの毎フレーム振動としてそのまま見えるため。
		*/
		[[nodiscard]] bool IsTaaEnabled(ViewMode viewMode) const;

		/** SSAO(XeGTAO)パス。設定変更は Ssao().Settings() 経由(Renderer/Private/SSAOPass.h)。 */
		[[nodiscard]] SSAOPass& Ssao() noexcept { return *_ssaoPass; }
		[[nodiscard]] const SSAOPass& Ssao() const noexcept { return *_ssaoPass; }

		/** トーンマップ(GT + sRGB OETF)パス。露出変更は Tonemap().Settings() 経由(Renderer/Private/TonemapPass.h)。 */
		[[nodiscard]] TonemapPass& Tonemap() noexcept { return *_tonemapPass; }
		[[nodiscard]] const TonemapPass& Tonemap() const noexcept { return *_tonemapPass; }

		/** 自動露出(ヒストグラム + EV100)パス。r.AutoExposure で有効/無効(Renderer/Private/AutoExposurePass.h)。 */
		[[nodiscard]] AutoExposurePass& AutoExposure() noexcept { return *_autoExposurePass; }
		[[nodiscard]] const AutoExposurePass& AutoExposure() const noexcept { return *_autoExposurePass; }

		/**
		* GPU オブジェクトピッキング(Renderer/Private/PickingPass.h)。結線層がビューポートのクリック座標で
		* RequestPick し、N フレーム後に TryConsumeResult で pickingId を受け取る(0 = 何もない。
		* pickingId → エンティティの解決は RenderSceneBinder)。
		*/
		[[nodiscard]] PickingPass& Picking() noexcept { return *_pickingPass; }
		[[nodiscard]] const PickingPass& Picking() const noexcept { return *_pickingPass; }

		/** GPU ピックを要求する(PickingPass への転送。ループが private ヘッダへ依存しないための口)。 */
		void RequestPick(uint32_t x, uint32_t y);

		/** 完了したピック結果を取り出す(同上の転送。true = outPickingId 有効。0 = 何もない)。 */
		[[nodiscard]] bool TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId);

	private:
		/** Render() のステージ間で受け渡すフレームローカル状態(パス私有型を含むため定義は .cpp)。 */
		struct FrameContext;

		// ---- Render() のステージ(呼び順に列挙)。各ステージは graph へパスを積み、成果を ctx へ書く。 ----
		void CollectDrawLists(FrameContext& ctx);            // draw list mask + feature collect + graph 寿命へコピー
		void AddShadowPasses(FrameContext& ctx);             // CSM + ローカルライトシャドウ
		void AddGBufferPasses(FrameContext& ctx);            // VisBuffer 経路 or レガシー直描き
		void AddDecalPasses(FrameContext& ctx);              // G-Buffer デカール(r.Decal。SSAO/ライティングより前)
		void AddEnvironmentMaintenancePasses(FrameContext& ctx); // SDSM リダクション / BRDF LUT / probe キャプチャ
		void AddSsaoPasses(FrameContext& ctx);
		void AddSsrPasses(FrameContext& ctx);               // Stochastic SSR(r.SSR。反射の最上層)
		void AddPickingPasses(FrameContext& ctx);
		void ResolveLightingInputs(FrameContext& ctx);       // IBL/ライト参照の解決(パスは積まない)
		void UpdateRayTracingAndProbeVolume(FrameContext& ctx); // BLAS/TLAS + gi.bakevolume
		void AddLightingPass(FrameContext& ctx);             // Clustered カリング + Deferred ライティング
		void AddPathTracerOverride(FrameContext& ctx);       // r.PathTracer: シーンカラーを差し替え
		void AddSkyAndCloudPasses(FrameContext& ctx);
		void AddTranslucentPass(FrameContext& ctx);          // 半透明 forward(スカイ/雲の後・TAA 前)
		void AddDebugSpherePasses(FrameContext& ctx);        // GI プローブ球 / ライティング参照球(HDR 段)
		void AddTemporalPasses(FrameContext& ctx);           // TAA + Bloom
		// 露出の解決: Manual は tonemap の固定露出を設定して無効ハンドル、Auto(r.AutoExposure)は
		// 自動露出パスを積んで状態バッファを返す。通常出力(Tonemap)とデバッグビュー(SceneColorHdr 等)で共有。
		[[nodiscard]] RGBufferHandle AddExposurePasses(FrameContext& ctx);
		[[nodiscard]] RGTextureHandle TryAddDebugViewPass(FrameContext& ctx); // 無効 = 可視化なし(view の ViewMode が通常描画)
		[[nodiscard]] RGTextureHandle AddOutputPasses(FrameContext& ctx);     // 露出/トーンマップ/FXAA/オーバーレイ
		// 置き換え表示(バッファ可視化/ワイヤフレーム)へ選択/操作オーバーレイ(アウトライン/ギズモ/軸ナビ)を合成
		[[nodiscard]] RGTextureHandle AddReplacementOverlayPasses(FrameContext& ctx, RGTextureHandle ldrColor);

		/**
		* 大気散乱のパス群(LUT 生成 CS ×4 → フルスクリーン合成)を graph へ積む。
		* LUT はトランジェント(毎フレーム再生成)。合成は premultiplied alpha ブレンド。
		* directionalLights は太陽方向の連動用(null 可。useDirectionalLightAsSun 時に先頭ライトを使う)。
		* 入出力は graph.Blackboard() の SceneColor/SceneDepth(合成後の SceneColor を Set し直す)。
		*/
		/**
		* ReflectionProbe のキャプチャ: probePosition から 6 面(90°FoV)のミニパイプライン
		* (G-Buffer + ライティング。SSAO/スカイ合成/ポストは省略、遠平面はスカイキューブで補完)を積み、
		* feature の SH/プリフィルタへ焼く。one-shot(トリガ時のみ)。
		*/
		void AddReflectionProbeCapturePasses(RenderGraph& graph, const RenderScene* scene,
			ReflectionProbeHandle probeHandle, const Vector3f& probePosition);

		void AddSkyAtmospherePasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
			const DirectionalLightFeature* directionalLights, SkyLightFeature* skyLight, RenderView& view);

		/** occlusion 判定の集計(256B)を readback して 1 行ログする(occlusionDebug 時のみ)。 */
		void AddOcclusionProbeReadback(RenderGraph& graph, const struct MeshletCullOutputs& cullOutputs,
			RenderViewState& state);

	private:

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::PipelineHandle _debugLightingSpheresPipeline{}; // ライティング参照スフィア(r.DebugLightingSpheres)
		std::unique_ptr<CascadedShadowRenderer> _shadowRenderer; // CSM+SDSM(r.Shadow / r.Shadow.Distance。太陽=先頭 DirectionalLight)
		std::unique_ptr<LocalShadowRenderer> _localShadowRenderer; // スポット/ポイントのシャドウ
		std::unique_ptr<MeshletShadowPass> _meshletShadowPass;     // メッシュレットシャドウラスタ(r.Shadow.Meshlet)
		std::unique_ptr<TranslucentPass> _translucentPass; // 半透明 forward(Translucent リスト消費。TAA 前)
		std::unique_ptr<VelocityPass> _velocityPass;     // TAA velocity(動的メッシュのみ・depth EQUAL)
		std::unique_ptr<TaaPass> _taaPass;               // TAA resolve(r.TAA。履歴は ViewId 毎)
		std::unique_ptr<BloomPass> _bloomPass;           // Bloom(r.Bloom。TAA 後の HDR へ)
		std::unique_ptr<DecalPass> _decalPass;           // G-Buffer デカール(r.Decal)
		std::unique_ptr<SSAOPass> _ssaoPass;
		std::unique_ptr<SsrPass> _ssrPass;               // Stochastic SSR(r.SSR。履歴 2 枚は内部所有)
		std::unique_ptr<ClusteredLightCulling> _clusteredLightCulling; // Clustered Deferred のライトカリング(r.Lighting.Clustered)
		std::unique_ptr<PickingPass> _pickingPass;                     // GPU ピッキング(要求フレームのみ実行)
		std::unique_ptr<SelectionOutlinePass> _selectionOutlinePass;   // 選択アウトライン(r.SelectionOutline)
		std::unique_ptr<AutoExposurePass> _autoExposurePass; // 自動露出(r.AutoExposure で切り替え)
		std::unique_ptr<TonemapPass> _tonemapPass;
		std::unique_ptr<FxaaPass> _fxaaPass;           // FXAA(r.Fxaa で切り替え。トーンマップ後の LDR へ)
		std::unique_ptr<DebugViewPass> _debugViewPass; // バッファ可視化(view の ViewMode で切り替え)
		std::unique_ptr<HzbPass> _hzbPass;             // 深度ピラミッド(Hi-Z 可視化 + 履歴 Hi-Z 生成。二相時は相1深度から履歴 cur へ 1 本)
		std::unique_ptr<MeshletCullPass> _meshletCullPass;           // VisBuffer: GPU カリング(LOD 選択込み)
		std::unique_ptr<VisBufferPass> _visBufferPass;               // VisBuffer: HW ラスタ(R32_UINT + 深度)
		std::unique_ptr<VisBufferSwRasterPass> _visBufferSwRasterPass; // VisBuffer: SW ラスタ(64bit アトミック。r.VisBuffer.SwRaster + 要 Int64Atomics)
		std::unique_ptr<VisBufferResolvePass> _visBufferResolvePass; // VisBuffer: マテリアルリゾルブ(G-Buffer 書き)
		// テンポラル履歴(TAA/SSR/Hi-Z/露出適応)は持たない: RenderViewState(RenderSystem 所有・
		// ViewportId 対応)が所有し、Render() が参照で受け取る。パイプライン再生成で履歴を失わない。
		std::unique_ptr<GridPass> _gridPass;           // エディタ床グリッド(view 設定 showGrid で切り替え)
		std::unique_ptr<EditorIconPass> _editorIconPass; // エディタ開発アイコン(view 設定 showEditorIcons で切り替え)
		std::unique_ptr<MeshStatsPass> _meshStatsPass;  // メッシュ統計オーバーレイ(view 設定 showMeshStats で切り替え)
		std::unique_ptr<WireframePass> _wireframePass;  // ワイヤフレーム表示(view 設定 ViewMode::Wireframe で置き換え)
		std::unique_ptr<DebugDrawPass> _debugDrawPass; // デバッグ描画フラッシュ(DebugDrawQueue のライン群)
		std::unique_ptr<GizmoPass> _gizmoPass;         // トランスフォームギズモ(表示は TransformGizmo::SetVisible)
		std::unique_ptr<ViewAxesPass> _viewAxesPass;   // 右上のワールド座標軸ナビ(view 設定 showViewAxes で切り替え)
		std::unique_ptr<HistoryDebugPass> _historyDebugPass; // 履歴バッファ検証(r.HistoryDebug で切り替え)
		std::unique_ptr<VolumetricCloudsPass> _volumetricCloudsPass; // ボリューメトリック雲(r.VolumetricClouds)
		std::unique_ptr<EnvironmentBackgroundPass> _environmentBackgroundPass; // HDR 環境マップ背景(SkyLight の equirect ソース設定時)
		std::unique_ptr<ProbeBakePass> _probeBakePass; // DXR プローブベイク(gi.bakeprobe。SH をアンビエントへ差し替え)
		std::unique_ptr<PathTracerPass> _pathTracerPass; // リファレンス・パストレーサ(r.PathTracer。DXR 必須)
		bool _applyGlobalPathTracer{ true }; // r.PathTracer(グローバル)をこの viewport にも適用するか(desc 由来)
		bool _environmentBackground{ true }; // 環境を背景に描くか。false=チェッカーボード背景(desc 由来)
	};
}
