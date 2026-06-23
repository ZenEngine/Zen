using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.AssetEditors;
using ZenEditor.App.Shell;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.App.Views;
using ZenEditor.App.Config;
using ZenEditor.ContentsBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Reflection.Config;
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
            ICommandRegistry commands = host.Commands;
            IKeymap keymap = host.Keymap;
            IMenuService menus = host.Menus;

            // アセット型でエディタを振り分ける。型別エディタが無い型はフォールバック(仮窓)。
            host.Services.GetService<IAssetEditorService>()?.RegisterFallback(new PlaceholderAssetEditorProvider());
            // "Material" 型はマテリアルエディタで開く。
            host.Services.GetService<IAssetEditorService>()?.RegisterProvider(new MaterialAssetEditorProvider());
            // "Texture2D" 型は Texture2DAsset の編集ウィンドウで開く。
            host.Services.GetService<IAssetEditorService>()?.RegisterProvider(new TextureAssetEditorProvider(host.Services));

            var mainWindowViewModel = host.Services.GetService<MainWindowViewModel>();
            var viewport = host.Services.GetService<ViewportService>();
            var ipc = host.Services.GetService<RuntimeIpc>();
            var undo = host.Services.GetService<IUndoService>();

            // ============================================================
            // 1) コマンド本体（id→handler）。メニューにもショートカットにも依存しない。
            // ============================================================
            commands.Register(new CommandDescriptor
            {
                Id = "Undo.Undo", Title = "Undo", Category = "Edit",
                CanExecute = _ => undo?.CanUndo ?? false,
                Execute = _ => undo?.Undo(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Undo.Redo", Title = "Redo", Category = "Edit",
                CanExecute = _ => undo?.CanRedo ?? false,
                Execute = _ => undo?.Redo(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Window.ResetLayout", Title = "Reset Layout", Category = "Window",
                Execute = _ => mainWindowViewModel?.ResetLayout(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Window.ThemeGallery", Title = "Theme Gallery", Category = "Window",
                Execute = _ => ThemeGalleryWindow.ShowSingleton(
                    (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Editor.Settings", Title = "Editor Settings…", Category = "Window",
                Execute = ctx =>
                {
                    if (ctx.Services.GetService<IConfigService>() is { } config)
                    {
                        // 表示対象は ISettingsUIProvider 実装クラスのみ([SettingsFile] の保存とは独立)。
                        Type? page = SettingsCatalog.Discover(typeof(CoreEditorPlugin).Assembly).FirstOrDefault();
                        if (page != null)
                        {
                            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
                            SettingsWindow.Open(owner, config.Open(page), ctx.Services.GetService<IUndoService>());
                        }
                    }
                },
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Window.MaterialEditor", Title = "Material Editor (sample)", Category = "Window",
                Execute = _ => MaterialEditorLauncher.OpenNew(
                    (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "File.Exit", Title = "Exit", Category = "File",
                Execute = _ => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.Shutdown(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Launch", Title = "Launch Runtime", Category = "Viewport",
                Execute = _ => viewport?.Start(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Stop", Title = "Stop Runtime", Category = "Viewport",
                Execute = _ => viewport?.Stop(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Viewport.CreateGameObject", Title = "Create GameObject", Category = "Viewport",
                Execute = _ => ipc?.CreateGameObjectAsync("New GameObject"),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Help.About", Title = "About Zen Editor", Category = "Help",
                Execute = _ => Debug.WriteLine("[Zen Editor] Avalonia editor — central command/keymap + plugins"),
            });
            // 「フォーカス中の Outliner VM」に対して動く（ctx.Source）。右クリックは MenuExtensions が、
            // F2 は InputManager が、いずれも対象ビューの DataContext を Source に載せる。
            // これで選択ペイロード(ISelectionService)とツリーアイテムの型不一致を回避する。
            commands.Register(new CommandDescriptor
            {
                Id = "Outliner.Rename", Title = "Rename", Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CanRenameSelected ?? false,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.BeginRenameSelected(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Outliner.Delete", Title = "Delete", Category = "Outliner",
                CanExecute = ctx => ctx.Selection.Count > 0,
                Execute = ctx => Debug.WriteLine($"[Outliner] Delete count={ctx.Selection.Count}"),
            });

            // Details パネルの値コピー/ペースト。フォーカス中の Details VM の選択行に対して動く。
            commands.Register(new CommandDescriptor
            {
                Id = "Details.CopyValue", Title = "Copy", Category = "Details",
                CanExecute = ctx => (ctx.Source as DetailPanelViewModel)?.CanCopySelected ?? false,
                Execute = ctx => { if (ctx.Source is DetailPanelViewModel vm) _ = vm.CopyValueAsync(vm.SelectedRow, ctx.Clipboard); },
            });
            commands.Register(new CommandDescriptor
            {
                Id = "Details.PasteValue", Title = "Paste", Category = "Details",
                CanExecute = ctx => (ctx.Source as DetailPanelViewModel)?.SelectedRow?.Handle is { ReadOnly: false },
                Execute = ctx => { if (ctx.Source is DetailPanelViewModel vm) _ = vm.PasteValueAsync(vm.SelectedRow, ctx.Clipboard); },
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.NewFolder", Title = "New Folder", Category = "Content Browser",
                Execute = ctx => ctx.Services.GetService<AssetViewModel>()?.CreateFolderCommand.Execute(null),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ShowInExplorer", Title = "Show in Explorer", Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => GetVirtualPath(o) != null),
                Execute = ShowInExplorer,
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Reimport", Title = "Reimport", Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false }),
                Execute = ctx => ctx.Services.GetService<AssetViewModel>()?.ReimportSelected(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Delete", Title = "Delete", Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false }),
                Execute = ctx => ctx.Services.GetService<AssetViewModel>()?.DeleteSelected(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ShowHeaderJson", Title = "Show Header (JSON)", Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null),
                Execute = ShowHeaderJson,
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ForceCookDebug", Title = "Force Cook (Debug)", Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null),
                Execute = ForceCookDebug,
            });
            commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ToggleFavorite", Title = "Toggle Favorite", Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => GetVirtualPath(o) != null),
                Execute = ctx =>
                {
                    if (ctx.Services.GetService<FavoritesStore>() is not { } store)
                    {
                        return;
                    }
                    foreach (object selected in ctx.Selection)
                    {
                        if (GetVirtualPath(selected) is { } vp)
                        {
                            store.Toggle(vp);
                        }
                    }
                },
            });

            // ============================================================
            // 2) 既定キーバインド（gesture→commandId）。層=Default、上書き可。
            //    Outliner.Delete は When でフォーカス文脈に限定（同キー別動作の土台）。
            // ============================================================
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Q"), CommandId = "File.Exit" });
            // Undo/Redo。テキスト編集中は TextBox 自身の undo が先に処理する(Handled)ので、
            // それ以外の文脈でエディタ操作の Undo として効く。Ctrl+Y を後に足してメニュー表示の代表 chord にする。
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Z"), CommandId = "Undo.Undo" });
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "Z"), CommandId = "Undo.Redo" });
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Y"), CommandId = "Undo.Redo" });
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "F5"), CommandId = "Viewport.Launch" });
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Shift, "F5"), CommandId = "Viewport.Stop" });
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "N"), CommandId = "Viewport.CreateGameObject" });
            keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F2"),
                CommandId = "Outliner.Rename",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });
            keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Delete"),
                CommandId = "Outliner.Delete",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });
            // テキスト編集中は TextBox が Ctrl+C/V を先に処理する(Handled)ため、行選択時のみ発火する。
            keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "C"),
                CommandId = "Details.CopyValue",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Details",
            });
            keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "V"),
                CommandId = "Details.PasteValue",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Details",
            });

            // ============================================================
            // 3) メニュー配置（commandId を参照するだけ）。ハンドル操作で文字列の繰り返しを排す。
            // ============================================================
            menus.Menu(MenuIds.MainMenu).Section("Core")
                .AddSubMenu("File", "MainMenu/File", "File")
                .AddSubMenu("Edit", "MainMenu/Edit", "Edit")
                .AddSubMenu("Viewport", "MainMenu/Viewport", "Viewport")
                .AddSubMenu("Window", "MainMenu/Window", "Window")
                .AddSubMenu("Help", "MainMenu/Help", "Help", order: 900);

            menus.Menu("MainMenu/File").Label("File").Section("Exit")
                .Add("File.Exit");

            menus.Menu("MainMenu/Edit").Label("Edit").Section("History")
                .Add("Undo.Undo")
                .Add("Undo.Redo");

            menus.Menu("MainMenu/Viewport").Label("Viewport")
                .Section("Run")
                    .Add("Viewport.Launch")
                    .Add("Viewport.Stop")
                .Section("Ipc")
                    .Add("Viewport.CreateGameObject");

            menus.Menu("MainMenu/Window").Label("Window")
                .Section("Default")
                    .Add("Window.ResetLayout")
                .Section("Prefs")
                    .Add("Editor.Settings")
                .Section("Dev")
                    .Add("Window.ThemeGallery")
                    .Add("Window.MaterialEditor");

            menus.Menu("MainMenu/Help").Label("Help").Section()
                .Add("Help.About");

            menus.Menu(MenuIds.OutlinerContextMenu).Section("Edit")
                .Add("Outliner.Rename")
                .Add("Outliner.Delete");

            menus.Menu(MenuIds.ContentBrowserContextMenu)
                .Section("Create")
                    .Add("ContentBrowser.NewFolder")
                .Section("Favorite")
                    .Add("ContentBrowser.ToggleFavorite")
                .Section("Asset")
                    .Add("ContentBrowser.Reimport")
                    .Add("ContentBrowser.Delete")
                .Section("Navigate")
                    .Add("ContentBrowser.ShowInExplorer")
                .Section("Debug")
                    .Add("ContentBrowser.ForceCookDebug")
                    .Add("ContentBrowser.ShowHeaderJson");

            // マテリアルエディタの MenuBar(File / Edit / Add)。各ウィンドウがこの menuId を描画する。
            MaterialEditorMenu.Register(commands, menus);
        }

        /// <summary>選択アイテム（アセットタイル or フォルダツリー）から仮想パスを取り出す。</summary>
        private static string? GetVirtualPath(object o) => o switch
        {
            AssetViewItem a => a.VirtualPath,
            TreeItem t => t.Path,
            _ => null,
        };

        private static void ShowInExplorer(CommandContext ctx)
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

        // 選択アセットの実ファイルから ZNAS ヘッダを読み、JSON で表示するデバッグ機能。
        private static void ShowHeaderJson(CommandContext ctx)
        {
            object? selected = ctx.Selection.FirstOrDefault(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null);
            if (selected == null
                || GetVirtualPath(selected) is not { } virtualPath
                || !AssetPathHelper.TryGetAssetPathToFilePath(virtualPath, out string real)
                || string.IsNullOrEmpty(real))
            {
                return;
            }

            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            JsonViewerWindow.Show(owner, $"Asset Header — {Path.GetFileName(real)}", BuildHeaderJson(real));
        }

        private static void ForceCookDebug(CommandContext ctx)
        {
            string[] virtualPaths = ctx.Selection
                .Where(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null)
                .Select(o => GetVirtualPath(o)!)
                .Distinct(StringComparer.Ordinal)
                .ToArray();
            if (virtualPaths.Length == 0)
            {
                return;
            }

            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            JsonViewerWindow.Show(owner, "Force Cook Debug", BuildForceCookDebugJson(ctx, virtualPaths));
        }

        private static string BuildForceCookDebugJson(CommandContext ctx, IReadOnlyList<string> virtualPaths)
        {
            var options = new JsonSerializerOptions { WriteIndented = true };
            IAssetTypeRegistry? typeRegistry = ctx.Services.GetService<IAssetTypeRegistry>();
            IAssetManager? assetManager = ctx.Services.GetService<IAssetManager>();
            string outputDirectory = Path.Combine(AppContext.BaseDirectory, "Saved", "CookDebug");

            object[] results = virtualPaths.Select(virtualPath => BuildForceCookDebugEntry(
                virtualPath,
                outputDirectory,
                typeRegistry,
                assetManager)).ToArray();

            return JsonSerializer.Serialize(new
            {
                command = "ForceCookDebug",
                outputDirectory,
                count = results.Length,
                results,
            }, options);
        }

        private static object BuildForceCookDebugEntry(
            string virtualPath,
            string outputDirectory,
            IAssetTypeRegistry? typeRegistry,
            IAssetManager? assetManager)
        {
            if (!AssetPathHelper.TryGetAssetPathToFilePath(virtualPath, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return new
                {
                    virtualPath,
                    success = false,
                    errors = new[] { "Could not resolve virtual path to real path." },
                };
            }

            if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
            {
                return new
                {
                    virtualPath,
                    realPath,
                    success = false,
                    errors = new[] { "Not a Zen asset file or header is invalid." },
                };
            }

            if (typeRegistry == null || !typeRegistry.TryGetTypeByWireId(header.AssetTypeId, out Type? assetType) || assetType == null)
            {
                return new
                {
                    virtualPath,
                    realPath,
                    assetId = header.AssetId.ToString(),
                    assetTypeId = header.AssetTypeId,
                    success = false,
                    errors = new[] { "Asset type is not registered." },
                };
            }

            if (!typeRegistry.TryGetType(assetType, out AssetTypeDescriptor descriptor))
            {
                return new
                {
                    virtualPath,
                    realPath,
                    assetId = header.AssetId.ToString(),
                    assetType = assetType.FullName,
                    success = false,
                    errors = new[] { "Asset type descriptor is not registered." },
                };
            }

            if (descriptor.Cooker == null)
            {
                return new
                {
                    virtualPath,
                    realPath,
                    assetId = header.AssetId.ToString(),
                    assetType = assetType.FullName,
                    success = false,
                    errors = new[] { "Asset type has no cooker." },
                };
            }

            if (assetManager == null || !assetManager.TryGetUntyped(new AssetHandle(header.AssetId), out IAsset asset))
            {
                return new
                {
                    virtualPath,
                    realPath,
                    assetId = header.AssetId.ToString(),
                    assetType = assetType.FullName,
                    runtimeResourceType = descriptor.Cooker.RuntimeResourceType,
                    success = false,
                    errors = new[] { "Asset is not loaded. Asset deserialize/load path is required before cooking this asset." },
                };
            }

            AssetCookResult cookResult = descriptor.Cooker.Cook(new AssetCookContext
            {
                Asset = asset,
                AssetId = header.AssetId,
                VirtualPath = virtualPath,
                OutputDirectory = outputDirectory,
                Options = descriptor.Cooker.CreateDefaultOptions(),
            });

            return new
            {
                virtualPath,
                realPath,
                assetId = header.AssetId.ToString(),
                assetType = assetType.FullName,
                runtimeResourceType = cookResult.RuntimeResourceType,
                success = cookResult.Success,
                payloadBytes = cookResult.Payload.Length,
                warnings = cookResult.Warnings,
                errors = cookResult.Errors,
            };
        }

        private static string BuildHeaderJson(string path)
        {
            var options = new JsonSerializerOptions { WriteIndented = true };
            if (!File.Exists(path))
            {
                return JsonSerializer.Serialize(new { error = "File not found", path }, options);
            }

            if (AssetFile.TryReadHeader(path, out AssetFileHeader header))
            {
                var dto = new
                {
                    path,
                    id = header.AssetId.ToString(),
                    typeId = header.AssetTypeId,
                    schemaVersion = header.SchemaVersion,
                    inputHash = HashHex(header.InputHash),
                    payloadHash = HashHex(header.PayloadHash),
                    imports = header.Imports.Select(g => g.ToString()).ToArray(),
                    softReferences = header.SoftReferences.Select(g => g.ToString()).ToArray(),
                    bulkChunks = header.BulkChunks.Select(c => new
                    {
                        kind = c.Kind.ToString(),
                        codec = c.Codec.ToString(),
                        rawSize = c.RawSize,
                        offset = c.Offset,
                        size = c.Size,
                    }).ToArray(),
                };
                return JsonSerializer.Serialize(dto, options);
            }

            // ZNAS でない(生ソース等)。デバッグとして素のファイル情報を返す。
            var info = new FileInfo(path);
            return JsonSerializer.Serialize(new
            {
                path,
                note = "Not a Zen asset file (ZNAS header not found). Raw source or unknown format.",
                extension = Path.GetExtension(path),
                sizeBytes = info.Length,
            }, options);
        }

        private static string HashHex(ContentHash hash)
        {
            byte[] bytes = new byte[ContentHash.Size];
            hash.WriteTo(bytes);
            return Convert.ToHexString(bytes);
        }
    }
}
