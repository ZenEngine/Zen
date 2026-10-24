using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.DetailPanel;

namespace ZenEditor.MaterialEditor.Integration
{
    public sealed class MaterialEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IUndoRedo _undo;
        private readonly IAssetManager _assets;
        private readonly IPropertyEditorRegistry _propertyEditors;
        private readonly ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry _customizations;
        private readonly IThumbnailService _thumbnails;
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview; // プレビュー基盤(未登録=枠は空)
        private readonly ILogService? _log; // 埋め込みが外れた理由の可視化(無言スキップ防止)

        public MaterialEditorContribution(
            IAssetEditorService editors,
            ICommandRegistry commands,
            IMenuService menus,
            IUndoRedo undo,
            IAssetManager assets,
            IPropertyEditorRegistry propertyEditors,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry customizations,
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
            // 詳細パネルの編集子レジストリ(アセット参照ピッカー込み)と customization レジストリ。
            // DetailPanelModule 登録の DI singleton を注入で受け取り(必須)、開くすべての経路へ渡す —
            // ここで new すると navigator 等のサービス欠け(Show in Content Browser が静かに消える)の
            // 温床になるので構築しない。
            _propertyEditors = propertyEditors;
            _customizations = customizations;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _editors.RegisterProvider(new MaterialAssetEditorProvider(_assets, _undo, _propertyEditors, _customizations, _thumbnails,
                _preview, _log));

            // 開発初期の「Material Editor (sample)」メニューは廃止(マテリアルはコンテンツブラウザの
            // アセットから開く。アセット無しの空グラフを開く経路 = MaterialEditorLauncher.OpenNew は残置)。
            MaterialEditorMenu.Register(_commands, _menus);
        }
    }
}
