#include "Launcher.h"

#include <ZnUi/UiApplication.h>
#include <ZnEntry/EngineLoop.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		EngineLoop engineLoop{};

		engineLoop.PreInit();

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		engineLoop.Shutdown();

		return 0;
	}
}
