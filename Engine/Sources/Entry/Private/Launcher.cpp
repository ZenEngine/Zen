#include "Launcher.h"

#include <ZnUi/UiApplication.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnFileSystem/ReflectionExport.h>
#include <memory>

#if ZEN_PLATFORM_WINDOWS
#include <ZnCore/Windows/WindowsWrapper.h>
#include <cstring>
#endif

namespace zen
{
	int32_t MainRun()
	{
#if ZEN_PLATFORM_WINDOWS
		// コマンドレット: リフレクションメタデータをエクスポートして終了する。
		// C#エディタ・バインディング生成のパイプライン入口(ビルド→エクスポート→生成)。
		if (std::strstr(::GetCommandLineA(), "-ExportReflection") != nullptr)
		{
			IFileProvider::GetPhysicalProvider().MakeDirectory(u8"Saved");
			return ExportReflectionToJson(u8"Saved/Reflection.json") ? 0 : 1;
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
