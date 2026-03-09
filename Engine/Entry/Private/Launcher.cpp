#include "Launcher.h"
#include <ZnAppCore/Application.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		std::unique_ptr<PlatformApplication> app{ PlatformApplication::CreateApplication() };
		if (!app)
		{
			return -1;
		}
		app->Exec();
		return 0;
	}
}
