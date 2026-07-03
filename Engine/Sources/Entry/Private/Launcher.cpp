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

		const std::unique_ptr<IEditorLink> editorLink{ CreateEditorLink() };
		engineLoop.SetEditorLink(editorLink.get());
		(void)editorLink->Start(51234);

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
