using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.UI.Services;

using ZenEditor.DetailPanel;
namespace ZenEditor.MaterialEditor.Integration
{
    public sealed class MaterialEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IUndoService _undo;
        private readonly IAssetManager _assets;
        private readonly AssetReferencePropertyEditor _assetEditor;
        private readonly IThumbnailService _thumbnails;

        public MaterialEditorContribution(
            IAssetEditorService editors,
            ICommandRegistry commands,
            IMenuService menus,
            IUndoService undo,
            IAssetManager assets,
            IAssetRegistry assetRegistry,
            IAssetTypeRegistry assetTypes,
            IThumbnailService thumbnails)
        {
            _editors = editors;
            _commands = commands;
            _menus = menus;
            _undo = undo;
            _assets = assets;
            _thumbnails = thumbnails;
            // アセット参照ピッカー(索引 IAssetRegistry + 型 IAssetTypeRegistry を直読み)。開くすべての経路へ渡す。
            _assetEditor = new AssetReferencePropertyEditor(assetRegistry, assetTypes);
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _editors.RegisterProvider(new MaterialAssetEditorProvider(_assets, _undo, _assetEditor, _thumbnails));

            _commands.Register(new CommandDescriptor
            {
                Id = "Window.MaterialEditor",
                Title = "Material Editor (sample)",
                Category = "Window",
                Execute = _ => MaterialEditorLauncher.OpenNew(Owner, _undo, _assetEditor, _thumbnails),
            });
            _menus.Menu("MainMenu/Window").Section("Dev")
                .Add("Window.MaterialEditor");

            MaterialEditorMenu.Register(_commands, _menus);
        }
    }
}
