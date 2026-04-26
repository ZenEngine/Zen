#include "Launcher.h"

#include <ZnUi/UiApplication.h>
#include <ZnEntry/EngineLoop.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		bool exitRequested = false;

		EngineLoop engineLoop{};

		engineLoop.PreInit();

		while (!exitRequested)
		{
			engineLoop.Tick();
		}

		return 0;
	}
}
