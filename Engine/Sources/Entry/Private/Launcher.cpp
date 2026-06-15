#include "Launcher.h"

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnFileSystem/FileLogSink.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnFileSystem/ReflectionExport.h>

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		if (CommandLine::Get().HasOption(u8"export-reflection"))
		{
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const Path savedDirectory{ Paths::SavedDirectory() };
			files.MakeDirectoryTree(savedDirectory);
			const Path reflectionPath{ PathOps::Combine(savedDirectory, u8"Reflection.json") };
			const TStringCast<char8_t> reflectionPathUtf8{ StrCast<char8_t>(reflectionPath) };
			return ExportReflectionToJson(reflectionPathUtf8.Get()) ? 0 : 1;
		}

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
