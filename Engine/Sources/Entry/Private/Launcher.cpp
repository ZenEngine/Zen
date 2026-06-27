#include "Launcher.h"

#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnFileSystem/FileLogSink.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		EngineLoop engineLoop{};
		// 合成ルート(アプリ)がエディタ用ビューポート client を生成して注入する。
		// EngineLoop は IViewportClient 基底のみ知り、EditorRuntime には依存しない。
		engineLoop.SetViewportClient(CreateEditorViewportClient());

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
