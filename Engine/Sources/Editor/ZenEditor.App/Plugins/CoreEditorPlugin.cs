using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.AssetEditors;
using ZenEditor.App.Shell;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.App.Views;
using ZenEditor.ContentsBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// エディタ本体機能を拡張ポイント API 経由で登録する組込みプラグイン（dogfooding）。
    /// </summary>
    internal sealed class CoreEditorPlugin : IEditorPlugin
    {
        public string Name => "Core Editor";

        public void RegisterServices(IServiceCollection services)
        {
            // Core サービスは ServiceConfig.AddCoreServices で登録済み。
        }

        public void Initialize(IEditorHost host)
        {
            IMenuService menus = host.Menus;

            // 既定のフォールバック・アセットエディタを登録（型別エディタは後勝ちで上書き可能）。
            host.Services.GetService<IAssetEditorService>()?.RegisterProvider(new PlaceholderAssetEditorProvider());

            // ---- MenuBar トップレベル ----
            menus.RegisterMenu(MenuIds.MainMenu);
            menus.RegisterMenu("MainMenu/File", "File");
            menus.RegisterMenu("MainMenu/Viewport", "Viewport");
            menus.RegisterMenu("MainMenu/Window", "Window");
            menus.RegisterMenu("MainMenu/Help", "Help");

            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "File", Label = "File", Section = "Core", Order = 0, SubMenuId = "MainMenu/File" });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "Viewport", Label = "Viewport", Section = "Core", Order = 10, SubMenuId = "MainMenu/Viewport" });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "Window", Label = "Window", Section = "Core", Order = 20, SubMenuId = "MainMenu/Window" });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "Help", Label = "Help", Section = "Core", Order = 900, SubMenuId = "MainMenu/Help" });

            // ---- Window ----
            var mainWindowViewModel = host.Services.GetService<MainWindowViewModel>();
            menus.AddItem("MainMenu/Window", new MenuItemEntry
            {
                Id = "Window.ResetLayout",
                Label = "Reset Layout",
                Execute = _ => mainWindowViewModel?.ResetLayout(),
            });
            menus.AddItem("MainMenu/Window", new MenuItemEntry
            {
                Id = "Window.ThemeGallery",
                Label = "Theme Gallery",
                Section = "Dev",
                Order = 100,
                Execute = _ => ThemeGalleryWindow.ShowSingleton(
                    (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow),
            });

            // ---- File ----
            menus.AddItem("MainMenu/File", new MenuItemEntry
            {
                Id = "File.Exit",
                Label = "Exit",
                Section = "Exit",
                Order = 100,
                Execute = _ => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.Shutdown(),
            });

            // ---- Viewport ----
            var viewport = host.Services.GetService<ViewportService>();
            var ipc = host.Services.GetService<RuntimeIpc>();

            menus.AddItem("MainMenu/Viewport", new MenuItemEntry
            {
                Id = "Viewport.Launch",
                Label = "Launch Runtime",
                Section = "Run",
                Order = 0,
                Execute = _ => viewport?.Start(),
            });
            menus.AddItem("MainMenu/Viewport", new MenuItemEntry
            {
                Id = "Viewport.Stop",
                Label = "Stop Runtime",
                Section = "Run",
                Order = 1,
                Execute = _ => viewport?.Stop(),
            });
            menus.AddItem("MainMenu/Viewport", new MenuItemEntry
            {
                Id = "Viewport.CreateGameObject",
                Label = "Create GameObject",
                Section = "Ipc",
                Order = 10,
                Execute = ctx => _ = ipc?.CreateGameObjectAsync("New GameObject"),
            });

            // ---- Help ----
            menus.AddItem("MainMenu/Help", new MenuItemEntry
            {
                Id = "Help.About",
                Label = "About Zen Editor",
                Execute = _ => Debug.WriteLine("[Zen Editor] Avalonia editor — viewport + plugins + MenuService"),
            });

            // ---- アウトライナー右クリック ----
            menus.RegisterMenu(MenuIds.OutlinerContextMenu);
            menus.AddItem(MenuIds.OutlinerContextMenu, new MenuItemEntry
            {
                Id = "Outliner.Rename",
                Label = "Rename",
                Section = "Edit",
                Order = 0,
                CanExecute = ctx => ctx.Selection.Count == 1,
                Execute = ctx => ctx.Selection.OfType<AbstractSceneOutlinerTreeItem>()
                    .FirstOrDefault()?.BeginRename(),
            });
            menus.AddItem(MenuIds.OutlinerContextMenu, new MenuItemEntry
            {
                Id = "Outliner.Delete",
                Label = "Delete",
                Section = "Edit",
                Order = 1,
                CanExecute = ctx => ctx.Selection.Count > 0,
                Execute = ctx => Debug.WriteLine($"[Outliner] Delete {Describe(ctx)}"),
            });

            // ---- コンテンツブラウザ右クリック ----
            menus.RegisterMenu(MenuIds.ContentBrowserContextMenu);
            menus.AddItem(MenuIds.ContentBrowserContextMenu, new MenuItemEntry
            {
                Id = "ContentBrowser.NewFolder",
                Label = "New Folder",
                Section = "Create",
                Order = 0,
                Execute = ctx => ctx.Services.GetService<AssetViewModel>()?.CreateFolderCommand.Execute(null),
            });
            menus.AddItem(MenuIds.ContentBrowserContextMenu, new MenuItemEntry
            {
                Id = "ContentBrowser.ShowInExplorer",
                Label = "Show in Explorer",
                Section = "Navigate",
                Order = 0,
                CanExecute = ctx => ctx.Selection.Any(o => GetVirtualPath(o) != null),
                Execute = ShowInExplorer,
            });
        }

        /// <summary>選択アイテム（アセットタイル or フォルダツリー）から仮想パスを取り出す。</summary>
        private static string? GetVirtualPath(object o) => o switch
        {
            AssetViewItem a => a.VirtualPath,
            TreeItem t => t.Item.GetPrimaryInternalItem()?.VirtualPath,
            _ => null,
        };

        private static void ShowInExplorer(MenuContext ctx)
        {
            foreach (object selected in ctx.Selection)
            {
                string? virtualPath = GetVirtualPath(selected);
                if (virtualPath == null ||
                    !AssetPathHelper.TryGetAssetPathToFilePath(virtualPath, out string real) ||
                    string.IsNullOrEmpty(real))
                {
                    continue;
                }

                // explorer.exe を Process.Start すると所有プロセスが残ることがあるため、
                // Windows シェル API を直接呼ぶ。
                WindowsExplorer.Reveal(real);
            }
        }

        private static string Describe(MenuContext ctx)
        {
            var names = ctx.Selection.OfType<AbstractSceneOutlinerTreeItem>().Select(i => i.DisplayName);
            return string.Join(", ", names);
        }
    }
}
