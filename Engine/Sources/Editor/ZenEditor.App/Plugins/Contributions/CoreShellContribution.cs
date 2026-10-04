using System;
using System.Diagnostics;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Views;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Core.Modules;
using ZenEditor.UI;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>シェル骨格: メインメニュー構成・Undo/Redo・Window/File/Help・エディタ設定。</summary>
    internal sealed class CoreShellContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly IUndoRedo _undo;
        private readonly MainWindowViewModel _mainWindow;
        private readonly IConfigService _config;
        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _propertyEditors; // 設定画面の DetailPanel にも共有編集子(アセットピッカー)を渡す
        private readonly IClipboardService _clipboard;
        private readonly ZenEditor.Core.ZenProject _project; // About(バージョン情報)に開いているプロジェクトを出す
        private readonly ZenEditor.Reflection.TypeRegistry? _types; // 設定の型参照(既定の GameRules 等)の候補
        private readonly ZenEditor.Core.Services.IToastService? _toasts;
        private readonly ZenEditor.Operations.Editor.EditorOperationsHost? _operations; // 制御 API の状態(Help > MCP 設定のコピー)

        public CoreShellContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            IUndoRedo undo,
            MainWindowViewModel mainWindow,
            IConfigService config,
            IClipboardService clipboard,
            ZenEditor.DetailPanel.IPropertyEditorRegistry propertyEditors,
            ZenEditor.Core.ZenProject project,
            ZenEditor.Reflection.TypeRegistry? types = null,
            ZenEditor.Core.Services.IToastService? toasts = null,
            ZenEditor.Operations.Editor.EditorOperationsHost? operations = null)
        {
            _toasts = toasts;
            _operations = operations;
            _project = project;
            _types = types;
            _propertyEditors = propertyEditors;
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _undo = undo;
            _mainWindow = mainWindow;
            _config = config;
            _clipboard = clipboard;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Undo.Undo",
                Title = "Undo",
                Category = "Edit",
                // 宛先はメインウィンドウが決める(アクティブなアセットタブの履歴、無ければレベル)。
                CanExecute = _ => _mainWindow.UndoCommand.CanExecute(null),
                Execute = _ => _mainWindow.UndoCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Undo.Redo",
                Title = "Redo",
                Category = "Edit",
                CanExecute = _ => _mainWindow.RedoCommand.CanExecute(null),
                Execute = _ => _mainWindow.RedoCommand.Execute(null),
            });
            // 現在のレベルを保存する(上部シェルフの Save と同経路)。Ctrl+S のグローバル既定。
            _commands.Register(new CommandDescriptor
            {
                Id = "File.SaveLevel",
                Title = "Save Level",
                Category = "File",
                ExternallyInvocable = true,
                Execute = _ => _mainWindow.SaveCommand.Execute(null),
            });
            // Save All: レベル + dirty な全アセット(Ctrl+Shift+S)。
            _commands.Register(new CommandDescriptor
            {
                Id = "File.SaveAll",
                Title = "Save All",
                Category = "File",
                ExternallyInvocable = true,
                Execute = _ => _mainWindow.SaveAllCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.ResetLayout",
                Title = "Reset Layout",
                Category = "Window",
                Execute = _ => _mainWindow.ResetLayout(),
            });
            // パネル表示(× で隠したパネルの復帰 / 浮き窓の再ドック / アクティブ化)。
            foreach ((string id, string title) in Docking.DockFactory.PanelIds)
            {
                string panelId = id;
                _commands.Register(new CommandDescriptor
                {
                    Id = "Window.Panel." + panelId,
                    Title = title,
                    Category = "Window",
                    Execute = _ => _mainWindow.ShowPanel(panelId),
                });
            }
            // 複数開けるパネルの追加(閉じると破棄。1 個目は従来どおり隠す運用)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.NewOutliner",
                Title = "New Outliner",
                Category = "Window",
                Execute = _ => _mainWindow.OpenExtraPane("Outliner"),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.NewContentBrowser",
                Title = "New Content Browser",
                Category = "Window",
                Execute = _ => _mainWindow.OpenExtraPane("ContentBrowser"),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.ThemeGallery",
                Title = "Theme Gallery",
                Category = "Window",
                ExternallyInvocable = true, // UI 点検を CLI から開けるように(zen command invoke Window.ThemeGallery)
                Execute = _ => ThemeGalleryView.ShowSingleton(),
            });
            // 設定は共有の範囲ごとに別のウィンドウ(Docs/Design/EditorSettings.md): Editor Preferences = 個人の設定 /
            // Project Settings = プロジェクトで共有する設定(中は使い道 = ゲーム / 制作・cook の見出しで分かれる)。
            // 振り分けは保存先の種類(SettingsCatalog.ScopeOf)= ページごとに書き分けない。
            // Parameter に設定クラスの型を渡すと、そのページを選んで開く(開いていれば切り替える)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Editor.Preferences",
                Title = "Editor Preferences…",
                Category = "Edit",
                Execute = ctx => OpenSettings(SettingsScope.Editor, ctx.Parameter as Type),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Project.Settings",
                Title = "Project Settings…",
                Category = "Edit",
                Execute = ctx => OpenSettings(SettingsScope.Project, ctx.Parameter as Type),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Editor.Restart",
                Title = "Restart Editor",
                Category = "File",
                // 起動時にしか読まれない設定([RequiresRestart(RuntimeAndEditor)])の反映。
                // 未保存の確認は通常の終了と同じ経路(MainWindow.OnClosing)を通る。
                Execute = _ =>
                {
                    if ((Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)
                        ?.MainWindow is MainWindow main)
                    {
                        main.RequestRestart();
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "File.Exit",
                Title = "Exit",
                Category = "File",
                // Shutdown() ではなくメイン窓を閉じる: 未保存の確認は MainWindow.OnClosing に 1 か所だけ置き、
                // X ボタンと同じ経路を通す(ShutdownMode.OnMainWindowClose なので閉じれば終了する)。
                Execute = _ => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)
                    ?.MainWindow?.Close(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Help.About",
                Title = "About Zen Editor",
                Category = "Help",
                Execute = _ => AboutView.Open(_project, _clipboard),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Help.CopyMcpConfig",
                Title = "Copy MCP Client Config",
                Category = "Help",
                Execute = _ => CopyMcpClientConfig(),
            });

            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Q"), CommandId = "File.Exit" });
            // Ctrl+S のグローバル既定 = 現在レベルの保存(アウトライナー/詳細パネル/コンテンツブラウザの空き)。
            // コンテンツブラウザでアセット選択中のときは ContentBrowser.Save(高 Priority)が上書きする。
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "S"), CommandId = "File.SaveLevel" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "S"), CommandId = "File.SaveAll" });
            // Undo/Redo。テキスト編集中は TextBox 自身の undo が先に処理する(Handled)ので、
            // それ以外の文脈でエディタ操作の Undo として効く。Ctrl+Y を後に足してメニュー表示の代表 chord にする。
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Z"), CommandId = "Undo.Undo" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "Z"), CommandId = "Undo.Redo" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Y"), CommandId = "Undo.Redo" });

            // メニューバーの並びは慣例どおり File → Edit → Viewport → Tools → Window → Help。
            // **セクションはその最小 order で並ぶ**(MenuService)ので、Tools(order 500・プラグインが Section("Tools") で
            // 足す)より後ろへ出したいものは、同じ Core セクションに置かず自分のセクションへ分ける
            // (Core に混ぜると Core の最小 order で Tools より前に出てしまい、Help が Tools の左に来る)。
            _menus.Menu(MenuIds.MainMenu).Section("Core")
                .AddSubMenu("File", "MainMenu/File", "File")
                .AddSubMenu("Edit", "MainMenu/Edit", "Edit")
                .AddSubMenu("Viewport", "MainMenu/Viewport", "Viewport");
            _menus.Menu(MenuIds.MainMenu).Section("Window")
                .AddSubMenu("Window", "MainMenu/Window", "Window", order: 600);
            _menus.Menu(MenuIds.MainMenu).Section("Help")
                .AddSubMenu("Help", "MainMenu/Help", "Help", order: 900);

            _menus.Menu("MainMenu/File").Label("File")
                .Section("Save")
                    .Add("File.SaveLevel")
                    .Add("File.SaveAll")
                .Section("Exit")
                    .Add("File.Exit");

            _menus.Menu("MainMenu/Edit").Label("Edit").Section("History")
                .Add("Undo.Undo")
                .Add("Undo.Redo")
                .Section("Settings")
                    .Add("Editor.Preferences")
                    .Add("Project.Settings");

            var windowMenu = _menus.Menu("MainMenu/Window").Label("Window");
            var panels = windowMenu.Section("Panels");
            foreach ((string id, _) in Docking.DockFactory.PanelIds)
            {
                panels.Add("Window.Panel." + id);
            }
            windowMenu
                .Section("NewPanes")
                    .Add("Window.NewOutliner")
                    .Add("Window.NewContentBrowser")
                .Section("Default")
                    .Add("Window.ResetLayout")
                .Section("Dev")
                    .Add("Window.ThemeGallery");

            _menus.Menu("MainMenu/Help").Label("Help").Section()
                .Add("Help.CopyMcpConfig")
                .Add("Help.About");
        }

        /// <summary>
        /// AI クライアントに書く MCP サーバーの設定(<c>zen --project … mcp</c>。Operations.md §5)をクリップボードへ入れ、
        /// このエディタの制御 API の状態(待ち受け中のポート / 止まっている)をトーストで知らせる。zen が見つからなければ黙って進まず理由を出す。
        /// </summary>
        private void CopyMcpClientConfig()
        {
            string? zen = ZenEditor.Operations.Headless.McpClientConfig.ResolveZenExeFromEditor(AppContext.BaseDirectory);
            if (zen == null)
            {
                _toasts?.Show($"zen の実行ファイルが見つかりません(ZenEditor.CLI をビルドするか、環境変数 {ZenEditor.Operations.Headless.McpClientConfig.ZenExeVariable} で場所を指定してください)",
                    ZenEditor.Core.Services.ToastSeverity.Error);
                return;
            }
            string? projectFile = ZenEditor.Core.EditorPaths.HasProject ? ZenEditor.Core.EditorPaths.ProjectFile : null;
            System.Collections.Generic.IReadOnlyList<string> args = ZenEditor.Operations.Headless.McpClientConfig.Arguments(Array.Empty<string>(), projectFile);
            _ = _clipboard.SetTextAsync(ZenEditor.Operations.Headless.McpClientConfig.Build("zen", zen, args));
            string status = _operations is { IsRunning: true }
                ? $"このエディタの制御 API: 待ち受け中(127.0.0.1:{_operations.Port}・操作 {_operations.Catalog.All.Count} 個)"
                : "このエディタの制御 API: 止まっています(Preferences > 外部からの操作 で有効にして再起動)";
            _toasts?.Show("MCP クライアント用の設定をコピーしました。" + status);
        }

        /// <summary>
        /// 設定ウィンドウを開く(置き場ごとに 1 つ)。表示対象は ISettingsUIProvider 実装クラス([SettingsFile] の保存とは独立)。
        /// 全ページを左ナビに並べ、選択したページを PropertyGrid で編集する。
        /// </summary>
        private void OpenSettings(SettingsScope scope, Type? select = null)
        {
            var pages = SettingsCatalog.Discover(scope,
                typeof(CoreShellContribution).Assembly,
                typeof(ZenEditor.ScriptData.GameProjectSettings).Assembly, // Game / Collision(共有・ゲーム)
                typeof(ZenEditor.Terrain.TerrainAttributeSettings).Assembly, // 地形の属性(共有・cook。Config/Terrain.toml)
                typeof(ZenEditor.Operations.Headless.OperationsProjectSettings).Assembly); // 外部からの操作の実行方針(共有。Config/Operations.toml)
            if (pages.Count > 0)
            {
                // 再起動は既存コマンド経由(設定の読み直し + 起動引数の組み立ては ViewportContribution 側の単一経路)。
                SettingsView.Open(scope, pages, _config, _undo, _clipboard, _propertyEditors,
                    () => _commands.TryInvoke("Viewport.Restart", new CommandContext { Source = "settings" }),
                    () => _commands.TryInvoke("Editor.Restart", new CommandContext { Source = "settings" }),
                    _types, select);
            }
        }
    }
}
