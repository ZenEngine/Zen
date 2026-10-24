#pragma once
#include <ZnUi/UiApi.h>
#include <memory>

namespace zen
{
	class Window;
	class PlatformBaseWindow;

	// OSウィンドウのUI側ラッパ(SwapChain の生成単位)。
	// ウィジェットではない(ウィジェットツリーは ZnUiCore の zen::ui::UiWidget が担う)。
	class ZNUI_API UiWindow
	{
	public:
		virtual ~UiWindow() = default;

		void Show();

		/**
		* ウィンドウを非表示にする(swapchain は保持=再 Show で再生成しない)。
		* 非可視の窓は UiApplication の描画ループがスキップする(隠れた swapchain へ Present しない契約)。
		*/
		void Hide();

		[[nodiscard]] bool IsVisible() const { return _visible; }

		/**
		* この窓の swapchain を FRAME_LATENCY_WAITABLE にするか(既定 true)。ペーシングゲートは
		* プロセスで 1 本が原則なので、プレビュー等の追加ウィンドウは Show() 前に false を設定する。
		*/
		void SetSwapChainWaitable(const bool waitable) { _swapChainWaitable = waitable; }
		[[nodiscard]] bool IsSwapChainWaitable() const { return _swapChainWaitable; }

		PlatformBaseWindow* GetPlatformWindow() const { return _platformWindow.get(); }

		void SetPlatformWindow(std::shared_ptr<PlatformBaseWindow> window)
		{
			_platformWindow = window;
		}

		double GetWidth() const { return _width; }
		double GetHeight() const { return _height; }

	protected:
		double _width{ 1280.0 };
		double _height{ 720.0 };
		bool _swapChainWaitable{ true };
		bool _visible{ false };
		std::shared_ptr<PlatformBaseWindow> _platformWindow;
	};
}
