#pragma once
#include <ZnUi/UiApi.h>
#include "UiSingleChildWidget.h"
#include <ZnCore/Math/Vector3.h>
#include <memory>

namespace zen
{
	class Window;
	class PlatformBaseWindow;

	class ZNUI_API UiWindow : public UiSingleChildWidget
	{
	public:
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