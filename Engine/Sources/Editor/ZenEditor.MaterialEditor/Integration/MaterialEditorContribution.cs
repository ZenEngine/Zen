using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.MaterialEditor.Integration
{
    public sealed class MaterialEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IUndoService _undo;
        private readonly AssetManager _assets;

        public MaterialEditorContribution(
            IAssetEditorService editors,
            ICommandRegistry commands,
            IMenuService menus,
            IUndoService undo,
            AssetManager assets)
        {
            _editors = editors;
            _commands = commands;
            _menus = menus;
            _undo = undo;
            _assets = assets;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _editors.RegisterProvider(new MaterialAssetEditorProvider(_assets, _undo));

            _commands.Register(new CommandDescriptor
            {
                Id = "Window.MaterialEditor",
                Title = "Material Editor (sample)",
                Category = "Window",
                Execute = _ => MaterialEditorLauncher.OpenNew(Owner, _undo),
            });
            _menus.Menu("MainMenu/Window").Section("Dev")
                .Add("Window.MaterialEditor");

            MaterialEditorMenu.Register(_commands, _menus);
        }
    }
}
