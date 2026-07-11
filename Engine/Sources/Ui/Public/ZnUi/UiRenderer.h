#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnEngine/ViewportId.h> // ViewportId / ViewportContextRegistry(描画対象を id で解決)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
#include <unordered_map>
#include <memory>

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

		/**
		* 描画するビューポートを設定する(所有しない)。コンポーザは毎フレーム、その Viewport を
		* オフスクリーンへ描かせ(`Viewport::Render`)、backbuffer へ合成して ImGui を重ねる。
		* シーン(features/カメラ)は Viewport 側が持つ(UI は scene を所有しない)。
		*/
		void SetViewport(ViewportContextRegistry* registry, ViewportId id)
		{
			_viewportRegistry = registry;
			_viewportId = id;
		}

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
		ViewportContextRegistry* _viewportRegistry{ nullptr }; // 描画対象の解決元(所有しない)
		ViewportId _viewportId{};                              // 描画する viewport(毎フレーム registry で解決=stale 回避)
		RenderSystem* _renderSystem{ nullptr };   // レンダラのグローバルサービス(所有しない)
		TaskSystem* _taskSystem{ nullptr };       // 並列記録の供給元(所有しない)
		rhi::PipelineHandle _compositePipeline{}; // オフスクリーン→backbuffer の合成 PSO(遅延生成)

		// ゲームUI(ZnUiCore)の発行。DrawList は UiSystem 所有(非所有)、バッチレンダラは遅延生成。
		std::unique_ptr<UiBatchRenderer> _gameUi{};
		const ui::UiDrawList* _gameUiDrawList{ nullptr };

		// スクリーンショット(TakeScreenShot): 次フレームの Present 直前に同期コピー→PNG 書き出し。
		String _screenshotRequestName{};
		bool _screenshotRequested{ false };
	};
}
