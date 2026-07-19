#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnEngine/ViewportDrawItem.h> // 合成する viewport 矩形(発行側=合成ルート/UI layout)
#include <ZnEngine/ViewportId.h> // ViewportId / ViewportContextRegistry(描画対象を id で解決)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
#include <unordered_map>
#include <memory>
#include <vector>

namespace zen::ui
{
	class UiDrawList;
}

namespace zen
{
	class TaskSystem;
	class UiWindow;
	class RenderGraphResourcePool;
	class RenderGraphProfiler;
	class ImGuiRenderer;
	class ConsoleWindow;
	class RenderGraphDebugWindow;
	class ViewportContext;
	class RenderSystem;
	class UiBatchRenderer;

	class ZNUI_API UiRenderer final : public IWindowEventListener
	{
	public:
		explicit UiRenderer(rhi::Device* device);
		~UiRenderer() override;

		void CreateViewport(UiWindow& window);
		void DrawWindows(UiWindow* window);

		/** ViewportId → context の解決元(所有しない)。矩形は持たない=どこへ描くかは draw item が決める。 */
		void SetViewportRegistry(ViewportContextRegistry* registry) { _viewportRegistry = registry; }

		/**
		* このフレームに合成する viewport 矩形(draw item)を設定する(コピー保持。リスト順=合成順)。
		* コンポーザは item ごとにオフスクリーンへ描かせ(`RenderViewport`)、backbuffer の item 矩形へ
		* 合成して GameUi/ImGui を重ねる。矩形は backbuffer の物理ピクセル空間(ViewportDrawItem 参照)。
		* シーン(features/カメラ)は ViewportContext 側が持つ(UI は scene を所有しない)。
		*/
		void SetViewportDrawItems(Span<const ViewportDrawItem> items);

		/** レンダラのグローバルサービス(シェーダ/ライティング PSO 等)を与える(所有しない)。上位が起動時に設定。
		* 合成 PSO のシェーダ取得と、RenderViewport への「どう描くか」の受け渡しに使う。 */
		void SetRenderSystem(RenderSystem* system) { _renderSystem = system; }

		/** 並列コマンド記録の供給元(非所有。EngineLoop が注入)。null なら RenderGraph は逐次記録。 */
		void SetTaskSystem(TaskSystem* taskSystem) { _taskSystem = taskSystem; }

		/**
		* ゲームUI(UiSystem)の記録済み DrawList を設定する(非所有)。設定すると Composite と
		* ImGui の間に GameUi パスが入り、毎フレームその内容を発行する(エディタImGuiが常に最前面)。
		*/
		void SetGameUiSource(const ui::UiDrawList* drawList) { _gameUiDrawList = drawList; }

		/**
		* ゲームUIのコンテンツスケール(論理px→物理px)。UiSystem::GetContentScale と同じ値を
		* 毎フレーム供給する(レイアウト・入力・描画で同一スケールを共有する契約)。
		*/
		void SetGameUiContentScale(const float scale) { _gameUiContentScale = scale; }

		//--- 入力は受け取らない(IWindowEventListenerのうちレンダラの関心はリサイズのみ)。
		//    キーバインドやImGui IOへの転送は InputRouter / ImGuiInputBackend が担当する。

		/** ウィンドウのリサイズにスワップチェーンを追従させる。 */
		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;

		/**
		* 次に描くフレームの合成結果(UI 込みの backbuffer)を PNG へ書き出す(TakeScreenShot コマンド)。
		* 出力先: ProjectSavedDirectory()/ScreenShots/。fileName 空ならタイムスタンプ名。
		* GPU 完了待ちのため実際の書き込みは数フレーム後(完了は stdout ログ)。
		*/
		void RequestScreenshot(StringView fileName);

	private:
		void DrawWindow_RenderThread(rhi::SwapChain* swapChain);
		void EnsureCompositePipeline();
		// backbuffer(Present 状態)を同期コピーで readback し、即 PNG 書き出す(グラフ外・Present 前)。
		void CaptureScreenshot(rhi::TextureHandle backBuffer);
		std::unordered_map<UiWindow*, std::unique_ptr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
		std::unique_ptr<RenderGraphResourcePool> _resourcePool{};
		std::unique_ptr<RenderGraphProfiler> _profiler{};
		std::unique_ptr<ImGuiRenderer> _imgui{};
		std::unique_ptr<ConsoleWindow> _console{};
		std::unique_ptr<RenderGraphDebugWindow> _renderGraphDebug{}; // rendergraph.debug の introspection パネル
		ViewportContextRegistry* _viewportRegistry{ nullptr };   // 描画対象の解決元(所有しない)
		std::vector<ViewportDrawItem> _viewportDrawItems{};      // このフレームの合成矩形(発行順=合成順。毎フレーム供給)
		RenderSystem* _renderSystem{ nullptr };   // レンダラのグローバルサービス(所有しない)
		TaskSystem* _taskSystem{ nullptr };       // 並列記録の供給元(所有しない)
		rhi::PipelineHandle _compositePipeline{}; // オフスクリーン→backbuffer の合成 PSO(遅延生成)

		// ゲームUI(ZnUiCore)の発行。DrawList は UiSystem 所有(非所有)、バッチレンダラは遅延生成。
		std::unique_ptr<UiBatchRenderer> _gameUi{};
		const ui::UiDrawList* _gameUiDrawList{ nullptr };
		float _gameUiContentScale{ 1.0f };	// 論理px→物理px(UiSystem と同値を毎フレーム供給)

		// スクリーンショット(TakeScreenShot): 次フレームの Present 直前に同期コピー→PNG 書き出し。
		String _screenshotRequestName{};
		bool _screenshotRequested{ false };
	};
}
