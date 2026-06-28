#include "Launcher.h"

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnEditorRuntime/EditorLink.h>
#include <ZnFileSystem/FileLogSink.h>
#include <memory>
#include <optional>

namespace zen
{
	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		// コマンドレット経路: --run=<Name> ならウィンドウ/RHI/EngineLoop を起動せず、コマンドを実行して終了する
		// (UE UCommandlet 相当)。ヘッドレスなので CI からも回せる。コマンドは reflection で発見される。
		if (const std::optional<StringView> commandletName{ CommandLine::Get().GetOptionValue(u8"run") })
		{
			return CommandletHost::Run(*commandletName, CommandLine::Get());
		}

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

		// エディタ(C# RuntimeChannel)へ接続して Hello を交換する。エディタ未起動でも
		// ベストエフォート(接続失敗は警告ログのみでランタイムは継続)。
		const std::unique_ptr<IEditorLink> editorLink{ CreateEditorLink() };
		(void)editorLink->Start(51234); // 接続可否は問わない(ベストエフォート。Start 内でログ済み)。

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		editorLink->Stop();
		engineLoop.Shutdown();
		moduleManager.UnloadModule(u8"Project");
		return 0;
	}
}
