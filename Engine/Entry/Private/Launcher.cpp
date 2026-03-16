#include "Launcher.h"
#include <ZnAppCore/Application.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		bool exitRequested = false;

		std::unique_ptr<PlatformApplication> app{ PlatformApplication::CreateApplication() };
		while (!exitRequested)
		{

		}

		return 0;
	}
}
