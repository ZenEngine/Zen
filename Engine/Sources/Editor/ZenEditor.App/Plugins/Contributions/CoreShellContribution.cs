using System;
using System.Diagnostics;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Views;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>シェル骨格: メインメニュー構成・Undo/Redo・Window/File/Help・エディタ設定。</summary>
    internal sealed class CoreShellContribution : IEditorContribution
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
                Id = "Undo.Undo", Title = "Undo", Category = "Edit",
                CanExecute = _ => _undo.CanUndo,
                Execute = _ => _undo.Undo(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Undo.Redo", Title = "Redo", Category = "Edit",
                CanExecute = _ => _undo.CanRedo,
                Execute = _ => _undo.Redo(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.ResetLayout", Title = "Reset Layout", Category = "Window",
                Execute = _ => _mainWindow.ResetLayout(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.ThemeGallery", Title = "Theme Gallery", Category = "Window",
                Execute = _ => ThemeGalleryWindow.ShowSingleton(Owner),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Editor.Settings", Title = "Editor Settings…", Category = "Window",
                Execute = _ =>
                {
                    // 表示対象は ISettingsUIProvider 実装クラスのみ([SettingsFile] の保存とは独立)。
                    Type? page = SettingsCatalog.Discover(typeof(CoreShellContribution).Assembly).FirstOrDefault();
                    if (page != null)
                    {
                        SettingsWindow.Open(Owner, _config.Open(page), _undo, _clipboard);
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.MaterialEditor", Title = "Material Editor (sample)", Category = "Window",
                Execute = _ => MaterialEditorLauncher.OpenNew(Owner, _undo),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "File.Exit", Title = "Exit", Category = "File",
                Execute = _ => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.Shutdown(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Help.About", Title = "About Zen Editor", Category = "Help",
                Execute = _ => Debug.WriteLine("[Zen Editor] Avalonia editor — central command/keymap + plugins"),
            });

            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Q"), CommandId = "File.Exit" });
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
                    .Add("Window.ThemeGallery")
                    .Add("Window.MaterialEditor");

            _menus.Menu("MainMenu/Help").Label("Help").Section()
                .Add("Help.About");

            // マテリアルエディタの MenuBar(File / Edit / Add)。各ウィンドウがこの menuId を描画する。
            MaterialEditorMenu.Register(_commands, _menus);
        }
    }
}
