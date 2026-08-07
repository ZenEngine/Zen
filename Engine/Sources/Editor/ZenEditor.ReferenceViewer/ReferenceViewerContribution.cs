using System.Linq;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.UI.Services;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>リファレンスビューアのメニュー拡張ポイント ID。</summary>
    internal static class ReferenceViewerMenus
    {
        /// <summary>グラフ上のノード右クリックメニュー(ビュー側が Source=ノード VM で開く)。</summary>
        public const string NodeContextMenu = "ReferenceViewer.NodeContextMenu";
    }

    /// <summary>
    /// コンテンツブラウザ右クリック > Reference Viewer。選択アセットを中心に参照関係
    /// (被参照=左 / 依存=右)を Nodify のグラフで表示する。
    /// ノード右クリックメニュー(Show in Content Browser 等)のコマンドもここが登録する。
    /// </summary>
    internal sealed class ReferenceViewerContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly AssetReferenceService _references;
        private readonly IAssetTypeRegistry _types;
        private readonly IThumbnailService _thumbnails;
        private readonly IAssetRegistry _registry;
        private readonly IContentBrowserNavigator _navigator;

        public ReferenceViewerContribution(
            ICommandRegistry commands,
            IMenuService menus,
            AssetReferenceService references,
            IAssetTypeRegistry types,
            IThumbnailService thumbnails,
            IAssetRegistry registry,
            IContentBrowserNavigator navigator)
        {
            _commands = commands;
            _menus = menus;
            _references = references;
            _types = types;
            _thumbnails = thumbnails;
            _registry = registry;
            _navigator = navigator;
        }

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

            // ノード右クリック > Show in Content Browser。対象はクリックされたノード(ctx.Source)。
            // Missing ノード(索引に無い=削除済み/未スキャン)は CanExecute で無効化。
            _commands.Register(new CommandDescriptor
            {
                Id = "ReferenceViewer.ShowInContentBrowser",
                Title = "Show in Content Browser",
                Category = "Reference Viewer",
                CanExecute = ctx => ctx.Source is ReferenceNodeViewModel { IsMissing: false } node
                    && _registry.TryGetAsset(node.Id, out _),
                Execute = ctx =>
                {
                    // パスはスナップショット時点で古い可能性があるため、索引から現在の記録を引き直す。
                    if (ctx.Source is ReferenceNodeViewModel node
                        && _registry.TryGetAsset(node.Id, out AssetRecord record))
                    {
                        _navigator.RevealAsset(record.Path);
                        // 別窓からの依頼なので、コンテンツブラウザを載せたメイン窓を前面へ
                        // (AssetReferencePropertyEditor の Reveal と同じ)。
                        (Application.Current?.ApplicationLifetime
                            as IClassicDesktopStyleApplicationLifetime)?.MainWindow?.Activate();
                    }
                },
            });
            _menus.Menu(ReferenceViewerMenus.NodeContextMenu).Section("Asset")
                .Add("ReferenceViewer.ShowInContentBrowser");
        }

        // 選択から「id を持つ最初のアセット」(=グラフの中心)を取り出す。.cs 等 id 無しは対象外。
        private static AssetViewItem? SelectedAsset(CommandContext ctx) =>
            ctx.Selection.OfType<AssetViewItem>().FirstOrDefault(i => !i.IsFolder && i.AssetId.IsValid);

        // 重複判定キー: 中心アセット単位(同じアセットのビューアは 1 枚・別アセットなら複数可)。
        private static string DedupeKeyFor(AssetId id) => $"ReferenceViewer:{id}";

        private void Open(AssetId id)
        {
            // 同じ中心アセットのビューアが既に開いていれば、新しいタブは作らず前面化する。
            if (ZenEditor.Controls.EditorTabWindow.TryActivateExisting(DedupeKeyFor(id)))
            {
                return;
            }

            var vm = new ReferenceViewerViewModel(_references, _types, _thumbnails);
            var view = new ReferenceViewerView { DataContext = vm };
            // タブ化契約(IEditorTabDocument)経由で開く。タイトル追従は汎用側が配線する。
            var tab = ZenEditor.Controls.EditorTabWindow.Open(view, vm, DedupeKeyFor(id));
            // ノードのダブルクリックで中心が変わる(Title 変化と同時)ので、重複判定キーも追従させる。
            vm.PropertyChanged += (_, e) =>
            {
                if (e.PropertyName == nameof(ReferenceViewerViewModel.Title))
                {
                    tab.DedupeKey = DedupeKeyFor(vm.Target);
                }
            };
            _ = vm.SetTargetAsync(id);
        }
    }
}
