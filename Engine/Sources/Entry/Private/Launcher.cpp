#include "Launcher.h"

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnEditorRuntime/EditorEngine.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnFileSystem/FileLogSink.h>

#include <cstdint>
#include <optional>

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		if (const std::optional<StringView> commandletName{ CommandLine::Get().GetOptionValue(u8"run") })
		{
			return CommandletHost::Run(*commandletName, CommandLine::Get());
		}

		EngineLoop engineLoop{};
		engineLoop.SetViewportClient(CreateEditorViewportClient());

		ModuleManager& moduleManager{ ModuleManager::Get() };
		if (!moduleManager.LoadModule(u8"Project"))
		{
			return 1;
		}

		engineLoop.PreInit();

		// エディタ連携サービスはサブシステムとして EditorEngine に載せる(登録=合成ルートの判断)。
		// EditorLinkSubsystem が接続・ログ転送・GPU キャプチャ通知のフックまで面倒を見る。
		EditorEngine editorEngine{};
		editorEngine.RegisterSubsystem<EditorLinkSubsystem>();
		if (editorEngine.InitializeSubsystems())
		{
			engineLoop.SetEditorLink(&editorEngine.GetRequiredSubsystem<EditorLinkSubsystem>());
		}

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		engineLoop.SetEditorLink(nullptr);      // link 破棄(下の Deinitialize)より先に参照を断つ
		editorEngine.DeinitializeSubsystems();  // フック解除 → 切断 → link 破棄
		engineLoop.Shutdown();
		moduleManager.UnloadModule(u8"Project");
		return 0;
	}
}
