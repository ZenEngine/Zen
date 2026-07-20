using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
using ZenEditor.UI.Services;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>
    /// コンテンツブラウザ右クリック > Reference Viewer。選択アセットを中心に参照関係
    /// (被参照=左 / 依存=右)を Nodify のグラフで表示する。
    /// </summary>
    internal sealed class ReferenceViewerContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly AssetReferenceService _references;
        private readonly IAssetTypeRegistry _types;
        private readonly IThumbnailService _thumbnails;

        public ReferenceViewerContribution(
            ICommandRegistry commands,
            IMenuService menus,
            AssetReferenceService references,
            IAssetTypeRegistry types,
            IThumbnailService thumbnails)
        {
            _commands = commands;
            _menus = menus;
            _references = references;
            _types = types;
            _thumbnails = thumbnails;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ReferenceViewer",
                Title = "Reference Viewer",
                Category = "Content Browser",
                CanExecute = ctx => SelectedAsset(ctx) != null,
                Execute = ctx =>
                {
                    if (SelectedAsset(ctx) is { } item)
                    {
                        Open(item.AssetId);
                    }
                },
            });
            _menus.Menu(MenuIds.ContentBrowserContextMenu).Section("Asset")
                .Add("ContentBrowser.ReferenceViewer", isVisible: c => c.AnyAsset());
        }

        // 選択から「id を持つ最初のアセット」(=グラフの中心)を取り出す。.cs 等 id 無しは対象外。
        private static AssetViewItem? SelectedAsset(CommandContext ctx) =>
            ctx.Selection.OfType<AssetViewItem>().FirstOrDefault(i => !i.IsFolder && i.AssetId.IsValid);

        private void Open(AssetId id)
        {
            var vm = new ReferenceViewerViewModel(_references, _types, _thumbnails);
            var window = new ReferenceViewerWindow { DataContext = vm };
            window.Show(Owner!);
            _ = vm.SetTargetAsync(id);
        }
    }
}
