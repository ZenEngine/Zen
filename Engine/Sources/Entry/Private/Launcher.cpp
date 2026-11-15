#include "Launcher.h"

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnEditorRuntime/AssetPlacementSubsystem.h>
#include <ZnEditorRuntime/TerrainBrushSubsystem.h>
#include <ZnEditorRuntime/ComponentEditVisualizerSubsystem.h>
#include <ZnEditorRuntime/AssetThumbnailSubsystem.h>
#include <ZnEditorRuntime/ViewportCaptureSubsystem.h>
#include <ZnEditorRuntime/EditorEngine.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>                // PlayStateMsg(Pause/Step の状態通知)
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(Send の型キー)
#include <ZnEditorRuntime/EditorPickingSubsystem.h>
#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEditorRuntime/RuntimeOperationSubsystem.h> // エディタからの operation の委譲(GameVerificationLoop.md §7.1)
#include "GameControlOperations.h"                      // game.reset / step / pause / resume + C# へ転送
#include <ZnEditorRuntime/PreviewSessionSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>
#include <ZnEditorRuntime/SceneViewportSubsystem.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnFileSystem/FileLogSink.h>

#include <ZenEnabledPlugins.generated.h> // 有効なプラグインの Game モジュール一覧(PluginCatalog が生成)

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace zen
{
	int32_t MainRun()
	{
		// Zen.log を別のランタイム(エディタの埋め込みランタイムなど)が掴んでいるときは Zen-2.log … へ書く
		// (同時に動かした検証用ランタイムのログが消えないように)。
		std::optional<FileLogSink> fileLogSink{};
		for (int32_t attempt{ 1 }; attempt <= 9; ++attempt)
		{
			std::u8string name{ u8"Zen" };
			if (attempt > 1)
			{
				name += u8"-";
				name += static_cast<char8_t>(u8'0' + attempt);
			}
			name += u8".log";
			fileLogSink.emplace(PathOps::Combine(Paths::SavedDirectory(), name.c_str()));
			if (fileLogSink->IsOpen())
			{
				break;
			}
			fileLogSink.reset();
		}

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
		// 有効なプラグインの Game モジュール(一覧は生成時に解決結果から確定。Docs/Design/Plugins.md §5)。
		// プラグインは本体の差し込み口(登録簿等)へ自分を載せるだけなので、読めなくても起動は続ける
		// (失敗は ModuleManager が警告する)。
		for (const generated::EnabledPluginModule& plugin : generated::kEnabledGamePluginModules)
		{
			(void)moduleManager.LoadModule(plugin.module);
		}

		engineLoop.PreInit();

		// エディタ連携サービスはサブシステムとして EditorEngine に載せる(登録=合成ルートの判断)。
		// 依存は ctor 注入(EngineLoop のサービス参照 + TickScheduler)。毎フレーム処理は各サブシステムが
		// TickFunction を TickScheduler へ登録して駆動される(EngineLoop はエディタを知らない)。
		// 描画結線(binder)は World の描画添付から引く=「この World は描画添付を持つ前提」の明示。
		RenderSceneBinder& renderBinding{ GetWorldRenderAttachment(engineLoop.GetEditorWorld()).Binding() };
		EditorEngine editorEngine{};
		editorEngine.RegisterSubsystem<EditorLinkSubsystem>();
		editorEngine.RegisterSubsystem<SceneSyncSubsystem>(
			engineLoop.GetEditorWorld(), engineLoop.GetResourceManager(),
			renderBinding, engineLoop.GetTickScheduler());
		// コンポーネント編集 visualizer の枠組み(コンポーネント型 → 編集用の表示・操作の登録表)。型ごとの中身は
		// ComponentEditVisualizerRegistry(標準 = Spline。プラグインは StartupModule で登録)。クリックと Delete は Picking が
		// 先にここへ渡し、ギズモは SceneSync の差し替え口。書き戻しは ComponentFieldsChangedMsg(エディタが Undo 1 件)。
		editorEngine.RegisterSubsystem<ComponentEditVisualizerSubsystem>(
			engineLoop.GetEditorWorld(), engineLoop.GetViewports(), engineLoop.GetClientList(),
			engineLoop.GetTickScheduler());
		editorEngine.RegisterSubsystem<EditorPickingSubsystem>(
			engineLoop.GetViewports(), renderBinding,
			engineLoop.GetClientList(), engineLoop.GetTickScheduler());
		// コンテンツブラウザからの D&D 中の配置プレビュー(ゴースト表示+接地平面レイ配置)。
		// 描画反映は変更マーク → binder flush に一本化(binder への直接依存なし)。
		editorEngine.RegisterSubsystem<AssetPlacementSubsystem>(
			engineLoop.GetEditorWorld(), engineLoop.GetResourceManager(),
			engineLoop.GetViewportClient(), engineLoop.GetViewports(), engineLoop.GetTickScheduler());
		// 地形ブラシ(ProceduralLandscape.md L1-c): ツール状態は IPC、入力は担当ビューポートの LMB 捕捉、
		// 適用は RenderScene の TerrainEditSession(GPU)。ストローク終了で差分をエディタへ返し物理を更新する。
		editorEngine.RegisterSubsystem<TerrainBrushSubsystem>(
			engineLoop.GetEditorWorld(), engineLoop.GetResourceManager(), renderBinding,
			engineLoop.GetViewportClient(), engineLoop.GetViewports(), engineLoop.GetTickScheduler());
		// アセットプレビュー(第 2 窓+PreviewScene+コントローラ)。要求は SceneSync の受信ポンプが
		// 型付き(PreviewRequest)で直接配送し、Ready 通知は EditorLink 依存で送る=手配線なし。
		// SceneSync より後に登録する(FrameBegin 内で「受信ポンプ → 要求適用」の順になる=同フレーム適用)。
		editorEngine.RegisterSubsystem<PreviewSessionSubsystem>(
			engineLoop.GetRenderSystem(), engineLoop.GetResourceManager(),
			engineLoop.GetViewports(), engineLoop.GetTickScheduler());
		// シーンビューポートペイン(エディタ側スプリッタ分割の追加ペイン=1 ペイン 1 埋め込み窓)。
		// 表示対象は Active World のシーン(play 切替へ毎フレーム追従する provider を渡す)。
		editorEngine.RegisterSubsystem<SceneViewportSubsystem>(
			engineLoop.GetRenderSystem(), engineLoop.GetViewports(), engineLoop.GetClientList(),
			[&engineLoop]() -> RenderScene*
			{
				WorldRenderAttachment* render{
					engineLoop.GetActiveWorld().Subsystems().Get<WorldRenderAttachment>() };
				return render != nullptr ? &render->Scene() : nullptr;
			},
			engineLoop.GetTickScheduler());
		// アセットサムネイルの窓なし描画(RenderAssetThumbnailMsg → readback → ReadyMsg)。
		editorEngine.RegisterSubsystem<AssetThumbnailSubsystem>(
			engineLoop.GetRenderSystem(), engineLoop.GetResourceManager(),
			engineLoop.GetViewports(), engineLoop.GetTickScheduler());
		// viewport.screenshot(CaptureViewportMsg → メインビューポートのヘッドレス描画 → PNG → ReadyMsg)。
		editorEngine.RegisterSubsystem<ViewportCaptureSubsystem>(
			engineLoop.GetViewportClient(), engineLoop.GetViewports(), engineLoop.GetTickScheduler());
		// play/stop(実行/編集モード)の統括(policy)。機構(GameWorld 生成/複製/破棄)は EngineLoop 側。
		// エディタ上のプレイ(PIE)の開始・停止を決める唯一の場所。
		editorEngine.RegisterSubsystem<PlaySessionSubsystem>(engineLoop.GetTickScheduler());
		// エディタから委譲された operation の受け口(名前 → ハンドラ。中身は下で合成ルートが登録する)。
		editorEngine.RegisterSubsystem<RuntimeOperationSubsystem>();
		(void)editorEngine.InitializeSubsystems();

		// play セッションの機構を結線する(EditorRuntime→Entry の逆依存を作らないため合成ルートが結ぶ)。
		if (PlaySessionSubsystem* play{ editorEngine.GetSubsystem<PlaySessionSubsystem>() })
		{
			play->SetPlayHandlers(
				[&engineLoop] { engineLoop.EnterPlay(); },
				[&engineLoop] { engineLoop.ExitPlay(); });
			// Play 前に揃える物(編集中の World の資産閉包 + 物理の結線。PlayPathUnificationPlan.md D2)。
			play->SetReadinessSources([&engineLoop]() -> World* { return &engineLoop.GetEditorWorld(); }, &engineLoop.GetResourceManager());
			// 実行側 client(GameViewportClient)の Stop 要求(Escape)は policy(ここ)の pending 経路へ戻す
			// (EngineLoop::ExitPlay を直接叩くと PlaySession の状態と食い違う)。
			engineLoop.SetStopRequestHandler([play] { play->RequestStop(); });
			// デバッグ用 Pause/Step の状態をエディタへ知らせる(ボタンの表示。真実はランタイムの時計)。
			if (EditorLinkSubsystem* const link{ editorEngine.GetSubsystem<EditorLinkSubsystem>() })
			{
				engineLoop.SetPlayStateNotifier([link](const EngineLoop::PlayStateInfo& state)
					{
						link->Send<PlayStateMsg>([&state](ProductBlobBuilder<PlayStateMsg>& builder)
							{
								builder.Root().playing = state.playing ? 1 : 0;
								builder.Root().pauseRequested = state.pauseRequested ? 1 : 0;
								builder.Root().pauseEffective = state.pauseEffective ? 1 : 0;
							});
					});
			}
			// --play: 起動直後に実行モードへ入る(スタンドアロン `--level=... --play` でゲームとして起動)。
			// 既定は編集モードのまま=camera.set/screenshot 等の自由カメラ運用を壊さない。
			if (CommandLine::Get().HasOption(u8"play"))
			{
				play->RequestPlay();
			}
		}
		// 検証ループの実行の境界(game.reset / step / pause / resume + C# の game.state / playtest.run …)。
		std::unique_ptr<GameControlOperations> gameControl{};
		if (PlaySessionSubsystem* play{ editorEngine.GetSubsystem<PlaySessionSubsystem>() })
		{
			if (RuntimeOperationSubsystem* operations{ editorEngine.GetSubsystem<RuntimeOperationSubsystem>() })
			{
				gameControl = std::make_unique<GameControlOperations>(
					engineLoop, *play, *operations, engineLoop.GetScriptHost(), engineLoop.GetTickScheduler());
			}
		}

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		gameControl.reset();                    // サブシステムより先に外す(tick 解除・ScriptHost の応答先を戻す)
		editorEngine.DeinitializeSubsystems();  // tick 解除 → applier 破棄 → フック解除 → 切断(逆順 Deinit)
		engineLoop.Shutdown();
		// 読んだ順の逆(プラグインの Game モジュール → Project)で全部ここで下ろす。Project だけ下ろしてプラグインを静的破棄
		// (ModuleManager のデストラクタ = Core の DLL の atexit)に任せると、Renderer の登録簿(RenderPipelineNodeRegistry 等)が
		// 先に壊れた後で ShutdownModule が登録解除を呼び、Debug では vector の erase の検査で落ちる(2026-11-07 RenderCheck の全撮影)。
		moduleManager.UnloadAll();
		return 0;
	}
}
