using Avalonia.Threading;
using ZenEditor.App.Config;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.UI;
using ZenEditor.Ipc;
using ZenEditor.Settings;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>ランタイム起動/停止と GameObject 生成。Viewport メニュー + F5 系ショートカット。</summary>
    internal sealed class ViewportContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly ViewportService _viewport;
        private readonly RuntimeChannel _channel;
        private readonly IConfigService _config;
        private readonly PlayModeService _playMode;
        private readonly StandaloneLaunchService _standalone;

        public ViewportContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            ViewportService viewport,
            RuntimeChannel channel,
            IConfigService config,
            PlayModeService playMode,
            StandaloneLaunchService standalone)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _viewport = viewport;
            _channel = channel;
            _config = config;
            _playMode = playMode;
            _standalone = standalone;
        }

        public void Contribute()
        {
            // ランタイムからのコマンド転送(Ctrl+Z 等)。埋め込みビューポートはキーボードフォーカスが
            // ランタイム側にあり、そのままではエディタのグローバルショートカットが効かないため、
            // ランタイムがコマンド id(例: "Undo.Undo")を送り返し、ここでレジストリ経由で起動する。
            _channel.On<ZenEditor.Generated.Cpp.EditorCommandMsgReader>(command =>
            {
                string commandId = command.CommandId;
                if (commandId.Length > 0)
                {
                    Dispatcher.UIThread.Post(() => _commands.TryInvoke(commandId, new CommandContext()));
                }
            });

            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Launch",
                Title = "Launch Runtime",
                Category = "Viewport",
                Execute = _ => _viewport.Start(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Stop",
                Title = "Stop Runtime",
                Category = "Viewport",
                Execute = _ => _viewport.Stop(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Restart",
                Title = "Restart Runtime",
                Category = "Viewport",
                ExternallyInvocable = true, // 設定変更後の再起動導線(設定画面のバー)から叩く
                // 起動時にしか読まれない設定([RequiresRestart])を反映するには、設定を読み直してから上げ直す。
                // ここで Apply を挟まないと、エディタ起動時の値のまま再起動して「変えたのに効かない」になる。
                Execute = _ =>
                {
                    RuntimeLaunchConfig.Apply(_viewport, _config.Load<RuntimeSettings>(), _channel);
                    _viewport.Start(); // 実体は Host.Restart(= 動いていれば落としてから上げ直す)
                },
            });
            // シェルフ ▶ 横の ▾ と同じ「Standalone Game で起動」(CLI/MCP の command.invoke からも叩ける)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Play.LaunchStandalone",
                Title = "Launch Standalone Game",
                Category = "Play",
                ExternallyInvocable = true,
                Execute = ctx => { _ = _standalone.LaunchAsync(); },
            });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "F5"), CommandId = "Viewport.Launch" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Shift, "F5"), CommandId = "Viewport.Stop" });

            // F = 選択をビューポートに収める。埋め込みビューポートはキーボードフォーカスがランタイム側にあり
            // (=ランタイムが直接 F を拾う)、ここで扱うのは Outliner / 詳細パネルにフォーカスがある場合。
            // ランタイムへ camera.frameselected を送り、選択の bounds 計算とカメラ移動はランタイムが行う。
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.FrameSelected",
                Title = "Frame Selected",
                Category = "Viewport",
                Execute = ctx => { _ = _channel.SendConsoleCommandAsync("camera.frameselected"); },
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F"),
                CommandId = "Viewport.FrameSelected",
                When = ctx =>
                {
                    string? panel = ctx.Keys.GetString("focusedPanel");
                    return panel == "Outliner" || panel == "Details";
                },
            });

            // End = 選択を床へスナップ。F と同じ 2 経路(ビューポート内はランタイムが直接拾う)。
            // 接地計算と書き戻し(Undo 用の TransformChanged Begin/Commit)はランタイムが行う。
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.SnapToFloor",
                Title = "Snap to Floor",
                Category = "Viewport",
                Execute = ctx => { _ = _channel.SendConsoleCommandAsync("scene.snaptofloor"); },
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "End"),
                CommandId = "Viewport.SnapToFloor",
                When = ctx =>
                {
                    string? panel = ctx.Keys.GetString("focusedPanel");
                    return panel == "Outliner" || panel == "Details";
                },
            });

            // 床グリッドの表示切替。描画の真実はランタイムの per-view 設定(RenderViewSettings.showGrid)で、
            // エディタは表示状態の複製(ViewportService.IsGridVisible)を持ち、常に明示値を送る。
            // 状態は PerUser 設定(EditorGeneralConfig.ShowGrid)へ保存し、次回起動でも復元する。
            EditorGeneralConfig general = _config.Load<EditorGeneralConfig>();
            _viewport.InitializeGridVisible(general.ShowGrid);
            _viewport.GridVisibilityChanged += () =>
            {
                EditorGeneralConfig saved = _config.Load<EditorGeneralConfig>();
                saved.ShowGrid = _viewport.IsGridVisible;
                _config.Save(saved);
                _menus.Invalidate(); // メニューのチェック表示を更新(ツールバー側から切り替えた場合)
            };

            // エディタ開発アイコン(viewport.icons)。グリッドと同じ機構(複製 + PerUser 永続 + 再接続 push)。
            _viewport.InitializeEditorIconsVisible(general.ShowEditorIcons);
            _viewport.EditorIconsVisibilityChanged += () =>
            {
                EditorGeneralConfig saved = _config.Load<EditorGeneralConfig>();
                saved.ShowEditorIcons = _viewport.IsEditorIconsVisible;
                _config.Save(saved);
                _menus.Invalidate();
            };

            // 開発アイコン表示のトグル。ビューポート内の G キーはランタイムがコマンド id を送り返す
            // (Ctrl+Z と同じ転送経路 = 表示状態の真実はエディタ側に保たれる)。Outliner / 詳細パネルに
            // フォーカスがある場合はエディタのキーマップ G で直接起動する(F と同形)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.ToggleEditorIcons",
                Title = "Toggle Editor Icons",
                Category = "Viewport",
                Execute = _ => _viewport.ToggleEditorIcons(),
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "G"),
                CommandId = "Viewport.ToggleEditorIcons",
                When = ctx =>
                {
                    string? panel = ctx.Keys.GetString("focusedPanel");
                    return panel == "Outliner" || panel == "Details";
                },
            });

            // F9 = スクリーンショット。撮影・保存・完了通知はランタイムの TakeScreenShot(開発機能)が担い、
            // エディタはコマンドを送るだけ。ビューポート内の F9 はランタイム自身のショートカットが拾うので、
            // ここはエディタ側パネルにフォーカスがある場合。
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Screenshot",
                Title = "Take Screenshot",
                Category = "Viewport",
                Execute = _ => _viewport.TakeScreenshot(),
            });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "F9"), CommandId = "Viewport.Screenshot" });

            // デバッグ用 Pause / Step(Docs/Design/PlayPause.md §10)。状態の真実はランタイムの時計で、ここは
            // コンソールコマンドを送るだけ。ビューポート内の Pause / F10 はランタイム自身のショートカットが拾う。
            _commands.Register(new CommandDescriptor
            {
                Id = "Play.TogglePause",
                Title = "Pause / Resume",
                Category = "Play",
                Execute = ctx => { _ = _playMode.TogglePauseAsync(); },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Play.Step",
                Title = "Step One Frame",
                Category = "Play",
                Execute = ctx => { _ = _playMode.StepAsync(); },
            });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "Pause"), CommandId = "Play.TogglePause" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "F10"), CommandId = "Play.Step" });

            // ギズモ共有状態(GizmoStateMsg の双方向 LWW)。エディタ発の変更はサービスが送信し、
            // ランタイム発(ビューポート内の W/E/R/X キー)はここで受けて複製へ適用する(再送なし)。
            // 永続(EditorGeneralConfig.GizmoSpace)はどちら発でも GizmoSpaceChanged 経由で保存される。
            _viewport.InitializeGizmoLocal(general.GizmoSpace == GizmoSpace.Local);
            _viewport.InitializeGizmoMode((byte)general.GizmoMode);
            _channel.On<ZenEditor.Generated.Cpp.GizmoStateChangedMsgReader>(state =>
                Dispatcher.UIThread.Post(() => _viewport.ApplyRemoteGizmoState(state.Mode, state.Space)));
            _viewport.GizmoSpaceChanged += () =>
            {
                EditorGeneralConfig saved = _config.Load<EditorGeneralConfig>();
                saved.GizmoSpace = _viewport.IsGizmoLocal ? GizmoSpace.Local : GizmoSpace.World;
                _config.Save(saved);
                _menus.Invalidate(); // メニューのチェック表示を更新(ツールバー/X キーから切り替えた場合)
            };
            _viewport.GizmoModeChanged += () =>
            {
                EditorGeneralConfig saved = _config.Load<EditorGeneralConfig>();
                saved.GizmoMode = (GizmoMode)_viewport.GizmoMode;
                _config.Save(saved);
            };

            // カメラ速度段階(camera.speed)。ギズモ状態と同じ双方向 LWW: エディタ発(スライダ)はサービスが
            // console command で送り、ランタイム発(RMB+ホイール/コンソール)は通知を受けて複製へ適用する(再送なし)。
            _viewport.InitializeCameraSpeed(general.CameraSpeed);
            _channel.On<ZenEditor.Generated.Cpp.CameraSpeedChangedMsgReader>(changed =>
                Dispatcher.UIThread.Post(() => _viewport.ApplyRemoteCameraSpeed(changed.Level)));
            _viewport.CameraSpeedChanged += () =>
            {
                EditorGeneralConfig saved = _config.Load<EditorGeneralConfig>();
                saved.CameraSpeed = _viewport.CameraSpeed;
                _config.Save(saved);
            };

            // 4 分割(2x2)。状態の真実はエディタ側(復元+明示値 push=viewport.split 0|1)。
            _viewport.InitializeViewportSplit(general.ViewportSplit);
            _viewport.ViewportSplitChanged += () =>
            {
                EditorGeneralConfig saved = _config.Load<EditorGeneralConfig>();
                saved.ViewportSplit = _viewport.IsViewportSplit;
                _config.Save(saved);
            };

            // ランタイム接続時に現在の表示状態を再適用する(ランタイムは既定値で起動するため、
            // 変更したまま再起動すると送り直さない限りエディタの表示とずれる)。
            _channel.RuntimeConnected += () => Dispatcher.UIThread.Post(() =>
            {
                _viewport.PushGridVisible();
                _viewport.PushEditorIconsVisible();
                _viewport.PushGiProbesVisible();
                _viewport.PushShowFlags(); // 描画機能(ポストプロセス等)の per-view フラグも再適用する
                _viewport.PushGizmoState();
                _viewport.PushCameraSpeed(); // カメラ速度段階(ランタイムは既定 4 で起動する)
                _viewport.PushTerrainBrush(); // 地形ブラシのツール状態(有効なら再接続後も捕捉を続ける)
                _viewport.ReopenScenePanes(); // 分割 ON なら追加ペイン窓を開き直す(設定は Ready 後に全量 push)
            });

            // グリッド/ギズモ軸空間のメニュー項目は廃止(ビューポートツールバーの「表示 ▾」と
            // ローカルトグルが正・状態の真実は ViewportService のまま)。
            _menus.Menu("MainMenu/Viewport").Label("Viewport")
                .Section("Run")
                    .Add("Viewport.Launch")
                    .Add("Viewport.Stop")
                .Section("Capture")
                    .Add("Viewport.Screenshot");
        }
    }
}
