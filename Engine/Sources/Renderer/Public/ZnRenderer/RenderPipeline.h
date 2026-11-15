#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRenderer/Upscale/TemporalUpscaler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderViewSettings.h>   // ViewMode(分岐選択)
#include <ZnRhi/RhiFwd.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class PsoCache;
	class RenderGraph;
	class RenderScene;
	class RenderView;
	class ViewState;
	class ShaderLibrary;

	/** Render の副産物(テスト / 診断用。ハンドルは渡した graph の Execute までだけ有効)。 */
	struct RenderPipelineDebugOutputs final
	{
		RenderBranch branch{ RenderBranch::Main };
		RGTextureHandle sceneColor{};   // 最終の HDR シーンカラー(内部解像度。Wireframe 分岐では無効)
		bool localExposure{ false };    // ローカル露出のグリッドが作られた
	};

	/**
	* 1 view を描く**パイプライン**。パス(XxxPass = PSO・永続リソースの所有者)を生成時に全部作って持ち、
	* <see cref="Render"/> が決まった順に呼ぶ。**実行順・分岐・段の間の受け渡しは RenderPipeline.cpp の Render に
	* 書いてある**(順番を変える = そこの行を入れ替える)。多くの段が読む共通の値は RenderFrame::blackboard(型で引く)、作ってすぐ隣が使う値は
	* Render 内の引数と戻り値で渡す。設計の根拠は Docs/Design/RenderPipeline.md。
	*
	* 差し替えの口は外部のテンポラルアップスケーラ 1 つだけ(ITemporalUpscaler。XeSS 等のプラグイン)。
	*
	* **スレッド契約**: 1 つの RenderPipeline 実体は Render 呼び出し単位で単一スレッド(パス実体と永続リソースを
	* 所有し、その一部は view 依存の可変状態を持ち得る)。並列に描くときは **viewport ごとに別実体**を使う
	* (RenderSystem::GetOrCreateViewportPipeline がそうしている。PSO は PsoCache で共有されるので実体の重複は軽い)。
	*
	* Render は「準備済みの view(定数 upload 済み)+ scene」を受けて RenderGraph へパス群を積み、最終色を返す。
	* view の準備(camera → RenderView・per-view 定数)は結線層(RenderViewport)の責務。
	* テンポラル履歴は ViewState(RenderSystem 所有・ViewportId 対応)が所有し、パイプライン再生成で失わない。
	*/
	class ZNRENDERER_API RenderPipeline final
	{
	public:
		RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
			const RenderPipelineDesc& settings = {});
		~RenderPipeline();

		RenderPipeline(const RenderPipeline&) = delete;
		RenderPipeline& operator=(const RenderPipeline&) = delete;

		/**
		* scene 単位の準備(マテリアルバッファの転送・スキニング・RT シーン / プローブ GI 等の view 非依存の更新)を graph へ積む。
		* scene につきエンジンフレーム(device のフレーム番号)1 回だけ実際に走る(RenderScene::TryBeginFramePrepare)。
		* Render() が内部で呼ぶので通常は呼ばなくてよい。view の分岐に依らない。
		*/
		void PrepareScene(RenderGraph& graph, const RenderScene& scene, bool pathTracerDemand = false);

		/**
		* view 1 枚ぶんのパス群を graph へ積み、最終色を返す。
		* `view` はサイズ・viewProj・per-view 定数(ViewConstants)が設定済みであること。
		* `state` は view(ViewportId)対応のテンポラル状態(RenderSystem::GetOrCreateViewState)。
		* `scene` が null なら空のシーンを描く(クリアのみ)。同一実体への呼び出しは直列(上のスレッド契約)。
		* 返すのは finalColor(LDR)。`outHdrOutputColor` を渡すと、HDR 表示(view.GetDisplayOutput())で Tonemap が書いた
		* hdrOutputColor(表示リニア)をそこへ返す(SDR 表示・置き換え表示では無効ハンドル)。HdrOutput.md §3。
		*/
		[[nodiscard]] RGTextureHandle Render(RenderGraph& graph, const RenderScene* scene,
			RenderView& view, ViewState& state, RGTextureHandle* outHdrOutputColor = nullptr,
			RenderPipelineDebugOutputs* outDebug = nullptr);

		/** 生成時の設定(パスとステップが読む)。 */
		[[nodiscard]] const RenderPipelineDesc& Settings() const noexcept { return _settings; }

		/** view の表示モードから実行分岐を選ぶ(Wireframe / バッファ可視化 / 通常)。 */
		[[nodiscard]] static RenderBranch SelectBranch(ViewMode viewMode) noexcept;

		/**
		* この view のテンポラル設定(内部解像度比 + サブピクセルジッタ)を解決する。答えるのは外部アップスケーラ(あれば)か標準 TAA。
		* 置き換え表示の分岐(Wireframe / バッファ可視化)とパストレーサ有効時は active=false・等倍(ジッタ無し)。
		* 結線層(ViewportRenderer)が view を組む前に呼ぶ。
		*/
		[[nodiscard]] TemporalViewSetup ResolveTemporalViewSetup(const RenderViewSettings& settings,
			const TemporalViewSetupRequest& request) const;

		/**
		* GPU ピッキングを積めるか(editorOverlays 有効のパイプラインだけ)。要求と結果の持ち主は view の状態
		* (ViewState::picking)で、パイプラインは持たない。入口(ゲーム側)は ViewportContext::RequestPick / TryTakePickResult。
		*/
		[[nodiscard]] bool SupportsPicking() const noexcept { return _settings.editorOverlays; }

		//--- 外部のテンポラルアップスケーラ(TemporalUpscaler.h)---

		/** 積んでいる外部アップスケーラ(null = 無し = 標準 TAA が走る)。 */
		[[nodiscard]] ITemporalUpscaler* TemporalUpscaler() const noexcept { return _temporalUpscaler.get(); }
		/** 実体を作ったときの登録世代(TemporalUpscalerGeneration() と違えば作り直しが要る)。 */
		[[nodiscard]] uint64_t TemporalUpscalerGenerationAtCreate() const noexcept { return _temporalUpscalerGeneration; }
		/**
		* 外部アップスケーラの実体を今の登録で作り直す(登録 / 解除 / 有効化 CVar の変化の後)。古い実体は SDK の GPU 資源を
		* 持ち得るので、呼び手が先に GPU を待つこと(RenderSystem がそうしている)。
		*/
		void RecreateTemporalUpscaler();

	private:
		struct Impl; // 持ち物(パスとステップ)。定義は RenderPipeline.cpp

		rhi::Device& _device;
		ShaderLibrary& _shaders;
		PsoCache& _psoCache;
		RenderPipelineDesc _settings;
		std::unique_ptr<Impl> _impl;
		std::unique_ptr<ITemporalUpscaler> _temporalUpscaler;
		uint64_t _temporalUpscalerGeneration{ 0 };
	};
}
