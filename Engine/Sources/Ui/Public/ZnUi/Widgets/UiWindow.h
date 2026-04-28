#pragma once
#include "UiSingleChildWidget.h"
#include <memory>

namespace zen
{
	class Window;
	class PlatformBaseWindow;

	class UiWindow : public UiSingleChildWidget
	{
	public:
		struct Arguments
		{
		};

		void Show();

		PlatformBaseWindow* GetPlatformWindow() const { return _platformWindow.get(); }

		void SetPlatformWindow(std::shared_ptr<PlatformBaseWindow> window)
		{
			_platformWindow = window;
		}

	protected:
		std::shared_ptr<PlatformBaseWindow> _platformWindow;
	};
}