#include "Launcher.h"

#include <ZnUi/UiApplication.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnFileSystem/FileLogSink.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnFileSystem/ReflectionExport.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/StringCast.h>
#include <memory>

#if ZEN_PLATFORM_WINDOWS
#include <ZnCore/Windows/WindowsWrapper.h>
#include <cstring>
#endif

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), "Zen.log") };
		FileLogSink fileLogSink{ logPath };

#if ZEN_PLATFORM_WINDOWS
		// コマンドレット: リフレクションメタデータをエクスポートして終了する。
		// C#エディタ・バインディング生成のパイプライン入口(ビルド→エクスポート→生成)。
		if (std::strstr(::GetCommandLineA(), "-ExportReflection") != nullptr)
		{
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const Path savedDirectory{ Paths::SavedDirectory() };
			files.MakeDirectoryTree(savedDirectory);
			const Path reflectionPath{ PathOps::Combine(savedDirectory, "Reflection.json") };
			const TStringCast<char8_t> reflectionPathUtf8{ StrCast<char8_t>(reflectionPath) };
			return ExportReflectionToJson(reflectionPathUtf8.Get()) ? 0 : 1;
		}
#endif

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
