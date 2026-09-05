using System.Collections.Generic;
using System.Linq;
using ZenEditor.AssetTools;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.UI;

namespace ZenEditor.PropertyMatrix
{
    /// <summary>
    /// コンテンツブラウザ右クリック > Property Matrix。選択アセット(複数可・型混在可)を
    /// 行、共通プロパティを列にした一括編集窓をタブ窓で開く。開くたびに新しい窓(重複判定なし)。
    /// </summary>
    internal sealed class PropertyMatrixContribution : IModuleContribution
    {
        public const string CommandId = "ContentBrowser.PropertyMatrix";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IAssetManager _assets;
        private readonly IAssetTypeRegistry _types;
        private readonly IAssetRegistry _registry;
        private readonly IPropertyEditorRegistry _editors;
        private readonly IAssetEditorService? _editorService;
        private readonly IClipboardService? _clipboard;
        private readonly IDetailCustomizationRegistry? _customizations;

        public PropertyMatrixContribution(
            ICommandRegistry commands,
            IMenuService menus,
            IAssetManager assets,
            IAssetTypeRegistry types,
            IAssetRegistry registry,
            IPropertyEditorRegistry editors,
            IAssetEditorService? editorService = null,
            IClipboardService? clipboard = null,
            IDetailCustomizationRegistry? customizations = null)
        {
            _commands = commands;
            _menus = menus;
            _assets = assets;
            _types = types;
            _registry = registry;
            _editors = editors;
            _editorService = editorService;
            _clipboard = clipboard;
            _customizations = customizations;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = CommandId,
                Title = "Property Matrix (Bulk Edit)",
                Category = "Content Browser",
                CanExecute = ctx => SelectedIds(ctx).Count > 0,
                Execute = ctx =>
                {
                    IReadOnlyList<AssetId> ids = SelectedIds(ctx);
                    if (ids.Count > 0)
                    {
                        Open(ids);
                    }
                },
            });
            _menus.Menu(MenuIds.ContentBrowserContextMenu).Section("Asset")
                .Add(CommandId, isVisible: c => c.AnyAsset());
        }

        /// <summary>選択から id を持つアセット(非フォルダ)を順序を保って取り出す。.cs 等 id 無しは対象外。</summary>
        internal static IReadOnlyList<AssetId> SelectedIds(CommandContext ctx) =>
            ctx.Selection.OfType<AssetViewItem>()
                .Where(i => !i.IsFolder && i.AssetId.IsValid)
                .Select(i => i.AssetId)
                .Distinct()
                .ToList();

        private void Open(IReadOnlyList<AssetId> ids)
        {
            var vm = new PropertyMatrixViewModel(_assets, _types, _registry, _editors, _editorService, _clipboard, _customizations);
            var view = new PropertyMatrixView { DataContext = vm };
            EditorTabWindow.Open(view, vm);
            _ = vm.LoadAsync(ids);
        }
    }
}
