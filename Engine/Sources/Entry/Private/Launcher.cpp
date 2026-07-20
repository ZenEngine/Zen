#include "Launcher.h"

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnEditorRuntime/EditorEngine.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorPickingSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>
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
		// アセットプレビュー窓の視点(orbit)。具象は合成ルートが知る=SetViewportClient と同じ層分離。
		engineLoop.SetPreviewViewportClientFactory([] { return CreateEditorViewportClient(); });

		ModuleManager& moduleManager{ ModuleManager::Get() };
		if (!moduleManager.LoadModule(u8"Project"))
		{
			return 1;
		}

		engineLoop.PreInit();

		// エディタ連携サービスはサブシステムとして EditorEngine に載せる(登録=合成ルートの判断)。
		// 依存は ctor 注入(EngineLoop のサービス参照 + TickScheduler)。毎フレーム処理は各サブシステムが
		// TickFunction を TickScheduler へ登録して駆動される(EngineLoop はエディタを知らない)。
		// 描画結線(binder)は World の描画添付から引く=「この World は描画添付を持つ前提」の明示。
		RenderSceneBinder& renderBinding{ GetWorldRenderAttachment(engineLoop.GetWorld()).Binding() };
		EditorEngine editorEngine{};
		editorEngine.RegisterSubsystem<EditorLinkSubsystem>();
		editorEngine.RegisterSubsystem<SceneSyncSubsystem>(
			engineLoop.GetWorld(), engineLoop.GetResourceManager(),
			renderBinding, engineLoop.GetTickScheduler());
		editorEngine.RegisterSubsystem<EditorPickingSubsystem>(
			engineLoop.GetRenderSystem(), renderBinding,
			engineLoop.GetViewportClient(), engineLoop.GetTickScheduler());
		(void)editorEngine.InitializeSubsystems();

		// アセットプレビュー窓の型付き要求(エディタ→ランタイム)と準備完了通知(ランタイム→エディタ)を
		// 配線する(EditorRuntime は窓の実体を知らず、EngineLoop はエディタリンクを知らない=合成ルートが結ぶ)。
		if (SceneSyncSubsystem* sync{ editorEngine.GetSubsystem<SceneSyncSubsystem>() })
		{
			sync->SetMeshPreviewHandlers(
				[&engineLoop](const uint64_t sessionId, const uint64_t requestId, const Guid& meshGuid)
				{
					engineLoop.RequestMeshPreviewOpen(meshGuid, requestId, sessionId);
				},
				[&engineLoop](uint64_t)
				{
					engineLoop.RequestMeshPreviewClose();
				});
		}
		if (EditorLinkSubsystem* link{ editorEngine.GetSubsystem<EditorLinkSubsystem>() })
		{
			engineLoop.SetMeshPreviewReadyCallback(
				[link](const uint64_t sessionId, const uint64_t hwnd)
				{
					link->SendMeshPreviewReady(sessionId, hwnd);
				});
		}

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		editorEngine.DeinitializeSubsystems();  // tick 解除 → applier 破棄 → フック解除 → 切断(逆順 Deinit)
		engineLoop.Shutdown();
		moduleManager.UnloadModule(u8"Project");
		return 0;
	}
}
