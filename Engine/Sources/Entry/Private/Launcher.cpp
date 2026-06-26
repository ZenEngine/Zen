#include "Launcher.h"

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Reflection/ReflectionJson.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/FileLogSink.h>
#include <ZnFileSystem/IFileProvider.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		if (CommandLine::Get().HasOption(u8"export-reflection"))
		{
			// リフレクション→JSON 構築は Core(Reflection)の責務。ここ(FileSystem を持つ層)は
			// その文字列をファイルへ書くだけ。
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const Path savedDirectory{ Paths::SavedDirectory() };
			files.MakeDirectoryTree(savedDirectory);
			const Path reflectionPath{ PathOps::Combine(savedDirectory, u8"Reflection.json") };
			const TStringCast<char8_t> reflectionPathUtf8{ StrCast<char8_t>(reflectionPath) };

			const String json{ SerializeReflectionToJson() };
			std::unique_ptr<IFileHandle> file{ files.OpenWrite(reflectionPathUtf8.Get()) };
			const bool ok{ file && file->Write(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(json.data()), json.size() }) };
			return ok ? 0 : 1;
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
