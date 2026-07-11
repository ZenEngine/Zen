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
		std::shared_ptr<PlatformBaseWindow> _platformWindow;
	};
}
