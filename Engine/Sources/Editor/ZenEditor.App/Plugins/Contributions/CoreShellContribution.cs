using System;
using System.Diagnostics;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Views;
using ZenEditor.Core.Services;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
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
        private readonly IUndoService _undo;
        private readonly MainWindowViewModel _mainWindow;
        private readonly IConfigService _config;
        private readonly IClipboardService _clipboard;

        public CoreShellContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            IUndoService undo,
            MainWindowViewModel mainWindow,
            IConfigService config,
            IClipboardService clipboard)
        {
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
                CanExecute = _ => _undo.CanUndo,
                Execute = _ => _undo.Undo(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Undo.Redo",
                Title = "Redo",
                Category = "Edit",
                CanExecute = _ => _undo.CanRedo,
                Execute = _ => _undo.Redo(),
            });
            // 現在のレベルを保存する(上部シェルフの Save と同経路)。Ctrl+S のグローバル既定。
            _commands.Register(new CommandDescriptor
            {
                Id = "File.SaveLevel",
                Title = "Save Level",
                Category = "File",
                Execute = _ => _mainWindow.SaveCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.ResetLayout",
                Title = "Reset Layout",
                Category = "Window",
                Execute = _ => _mainWindow.ResetLayout(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.ThemeGallery",
                Title = "Theme Gallery",
                Category = "Window",
                Execute = _ => ThemeGalleryWindow.ShowSingleton(Owner),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Editor.Settings",
                Title = "Editor Settings…",
                Category = "Window",
                Execute = _ =>
                {
                    // 表示対象は ISettingsUIProvider 実装クラス([SettingsFile] の保存とは独立)。
                    // 全ページを左ナビに並べ、選択したページを PropertyGrid で編集する。
                    var pages = SettingsCatalog.Discover(typeof(CoreShellContribution).Assembly);
                    if (pages.Count > 0)
                    {
                        SettingsWindow.Open(Owner, pages, _config, _undo, _clipboard);
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "File.Exit",
                Title = "Exit",
                Category = "File",
                Execute = _ => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.Shutdown(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Help.About",
                Title = "About Zen Editor",
                Category = "Help",
                Execute = _ => Debug.WriteLine("[Zen Editor] Avalonia editor — central command/keymap + plugins"),
            });

            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Q"), CommandId = "File.Exit" });
            // Ctrl+S のグローバル既定 = 現在レベルの保存(アウトライナー/詳細パネル/コンテンツブラウザの空き)。
            // コンテンツブラウザでアセット選択中のときは ContentBrowser.Save(高 Priority)が上書きする。
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "S"), CommandId = "File.SaveLevel" });
            // Undo/Redo。テキスト編集中は TextBox 自身の undo が先に処理する(Handled)ので、
            // それ以外の文脈でエディタ操作の Undo として効く。Ctrl+Y を後に足してメニュー表示の代表 chord にする。
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Z"), CommandId = "Undo.Undo" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "Z"), CommandId = "Undo.Redo" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Y"), CommandId = "Undo.Redo" });

            _menus.Menu(MenuIds.MainMenu).Section("Core")
                .AddSubMenu("File", "MainMenu/File", "File")
                .AddSubMenu("Edit", "MainMenu/Edit", "Edit")
                .AddSubMenu("Viewport", "MainMenu/Viewport", "Viewport")
                .AddSubMenu("Window", "MainMenu/Window", "Window")
                .AddSubMenu("Help", "MainMenu/Help", "Help", order: 900);

            _menus.Menu("MainMenu/File").Label("File").Section("Exit")
                .Add("File.Exit");

            _menus.Menu("MainMenu/Edit").Label("Edit").Section("History")
                .Add("Undo.Undo")
                .Add("Undo.Redo");

            _menus.Menu("MainMenu/Window").Label("Window")
                .Section("Default")
                    .Add("Window.ResetLayout")
                .Section("Prefs")
                    .Add("Editor.Settings")
                .Section("Dev")
                    .Add("Window.ThemeGallery");

            _menus.Menu("MainMenu/Help").Label("Help").Section()
                .Add("Help.About");
        }
    }
}
