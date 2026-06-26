#include "Launcher.h"

#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnFileSystem/FileLogSink.h>

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		EngineLoop engineLoop{};
		ModuleManager& moduleManager{ ModuleManager::Get() };
		if (!moduleManager.LoadModule(u8"Project"))
		{
			return 1;
		}
		engineLoop.PreInit();

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		engineLoop.Shutdown();
		moduleManager.UnloadModule(u8"Project");
		return 0;
	}
}
