#include "Launcher.h"
#include <ZnAppCore/Window.h>
#include <ZnAppCore/Application.h>
#include <ZnEntry/EngineLoop.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		bool exitRequested = false;

		EngineLoop engineLoop{};
		std::unique_ptr<PlatformApplication> app{ PlatformApplication::CreateApplication() };

		WindowCreateInfo windowCreateInfo{};
		std::shared_ptr<PlatformBaseWindow> window = app->MakeWindow(windowCreateInfo);
		window->Show();
		engineLoop.PreInit(window.get());

		while (!exitRequested)
		{
			engineLoop.Tick();
		}

		return 0;
	}
}
