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
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview; // プレビュー基盤(未登録=枠は空)
        private readonly ILogService? _log; // 埋め込みが外れた理由の可視化(無言スキップ防止)

        public MaterialEditorContribution(
            IAssetEditorService editors,
            ICommandRegistry commands,
            IMenuService menus,
            IUndoService undo,
            IAssetManager assets,
            AssetReferencePropertyEditor assetEditor,
            IThumbnailService thumbnails,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null)
        {
            _editors = editors;
            _commands = commands;
            _menus = menus;
            _undo = undo;
            _assets = assets;
            _thumbnails = thumbnails;
            _preview = preview;
            _log = log;
            // アセット参照ピッカー。DetailPanelModule 登録の DI singleton を注入で受け取り(必須)、
            // 開くすべての経路へ渡す — ここで new すると navigator 等のサービス欠け
            // (Show in Content Browser が静かに消える)の温床になるので構築しない。
            _assetEditor = assetEditor;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _editors.RegisterProvider(new MaterialAssetEditorProvider(_assets, _undo, _assetEditor, _thumbnails,
                _preview, _log));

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
