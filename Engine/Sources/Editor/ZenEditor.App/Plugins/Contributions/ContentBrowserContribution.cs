using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.App.Shell;
using ZenEditor.App.Views;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// コンテンツブラウザのコマンド(新規フォルダ/リネーム/再インポート/削除/お気に入り/デバッグ)、
    /// ショートカット、右クリックメニューを登録する。VM・レジストリは ctor 注入(locator なし)。
    /// </summary>
    internal sealed class ContentBrowserContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly AssetViewModel _assets;
        private readonly FavoritesStore _favorites;
        private readonly IAssetTypeRegistry _typeRegistry;
        private readonly IAssetManager _assetManager;
        private readonly IContentMount _mount;

        public ContentBrowserContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            AssetViewModel assets,
            FavoritesStore favorites,
            IAssetTypeRegistry typeRegistry,
            IAssetManager assetManager,
            IContentMount mount)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _assets = assets;
            _favorites = favorites;
            _typeRegistry = typeRegistry;
            _assetManager = assetManager;
            _mount = mount;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.NewFolder",
                Title = "New Folder",
                Category = "Content Browser",
                Execute = _ => _assets.CreateFolderCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ShowInExplorer",
                Title = "Show in Explorer",
                Category = "Content Browser",
                // 選択があればそれを、無ければ現在フォルダを開く(空き領域メニュー対応)。
                CanExecute = ctx => ctx.Selection.Any(o => GetVirtualPath(o) != null) || CurrentFolderReal() != null,
                Execute = ShowInExplorer,
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Rename",
                Title = "Rename",
                Category = "Content Browser",
                CanExecute = _ => _assets.CanRenameSelected,
                Execute = _ => _assets.BeginRenameSelected(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Save",
                Title = "Save",
                Category = "Content Browser",
                // 未保存(dirty)のアセットが選択にあるとき有効。ロード済みアセットを AssetManager から id で
                // 取り、型に依らない SaveAsync(asset) へ渡す(テクスチャ/マテリアル/シーンすべて同経路)。
                CanExecute = ctx => ctx.AnyDirty(),
                Execute = ctx =>
                {
                    foreach (AssetViewItem item in ctx.Assets())
                    {
                        if (item.IsDirty && _assetManager.TryGetUntyped(new AssetHandle(item.AssetId), out Asset asset))
                        {
                            _ = SaveAssetAsync(asset);
                        }
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Duplicate",
                Title = "Duplicate",
                Category = "Content Browser",
                CanExecute = ctx => (ctx.Source as AssetViewModel)?.CanDuplicateSelected ?? false,
                Execute = ctx => (ctx.Source as AssetViewModel)?.DuplicateSelected(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Reimport",
                Title = "Reimport",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false }),
                Execute = _ => _assets.ReimportSelected(),
            });
            // 削除は「フォーカス/右クリックされたパネル」(ctx.Source)に対して動く。
            // アセットグリッド = アセット + フォルダ、フォルダツリー = フォルダ(中身ごと)。
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Delete",
                Title = "Delete",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Source switch
                {
                    AssetViewModel a => a.CanDeleteSelected,
                    DirectoryTreeViewModel t => t.CanDeleteSelected,
                    _ => false,
                },
                Execute = ctx =>
                {
                    switch (ctx.Source)
                    {
                        case AssetViewModel a: a.DeleteSelected(); break;
                        case DirectoryTreeViewModel t: t.DeleteSelected(); break;
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ShowHeaderJson",
                Title = "Show Header (JSON)",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null),
                Execute = ShowHeaderJson,
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ForceCookDebug",
                Title = "Force Cook (Debug)",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null),
                Execute = ForceCookDebug,
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ToggleFavorite",
                Title = "Toggle Favorite",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.Any(o => GetVirtualPath(o) != null),
                Execute = ctx =>
                {
                    foreach (object selected in ctx.Selection)
                    {
                        if (GetVirtualPath(selected) is { } vp)
                        {
                            _favorites.Toggle(vp);
                        }
                    }
                },
            });

            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.SelectAll",
                Title = "Select All",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Source is AssetViewModel or DirectoryTreeViewModel,
                Execute = ctx =>
                {
                    switch (ctx.Source)
                    {
                        case AssetViewModel a: a.SelectAll(); break;          // グリッド: 表示中アイテム
                        case DirectoryTreeViewModel t: t.SelectAll(); break;  // ツリー: フォルダ
                    }
                },
            });

            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Delete"),
                CommandId = "ContentBrowser.Delete",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "A"),
                CommandId = "ContentBrowser.SelectAll",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F2"),
                CommandId = "ContentBrowser.Rename",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "D"),
                CommandId = "ContentBrowser.Duplicate",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "S"),
                CommandId = "ContentBrowser.Save",
                // コンテンツブラウザにフォーカスがあり、**アセットが選択されている**ときだけ資産保存にする。
                // Priority を上げてグローバルの File.SaveLevel に勝つ。アセット未選択(フォルダ/空)ならレベル保存へ委ねる。
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser" && ctx.AnyAsset(),
                Priority = 10,
            });

            // "New Asset" サブメニュー: 作成可能型(Factory 持ち)を列挙し、型ごとに作成コマンド + 子メニュー項目を作る。
            IMenuSection newAssetMenu = _menus.Menu("ContentBrowser.NewAssetMenu").Label("New Asset").Section();
            foreach (AssetTypeDescriptor descriptor in _typeRegistry.CreatableTypes.OrderBy(d => d.DisplayName))
            {
                AssetTypeDescriptor captured = descriptor;
                string commandId = "ContentBrowser.Create." + (descriptor.Type.FullName ?? descriptor.Type.Name);
                _commands.Register(new CommandDescriptor
                {
                    Id = commandId,
                    Title = descriptor.DisplayName,
                    Category = "Content Browser",
                    CanExecute = ctx => ctx.Source is AssetViewModel, // グリッド(現在フォルダ)に作る
                    Execute = _ => _assets.CreateAsset(captured),
                });
                newAssetMenu.Add(commandId);
            }

            // 右クリックメニューは選択状態で項目を出し分ける(配置レベルの表示可否 = IsVisible)。
            // 述語は ContentSelection の拡張メソッドに集約(UE UToolMenus の IsActionVisibleDelegate 相当)。
            // 例: フォルダ選択時は「New Asset」を出さない / リネームは単一選択時のみ / 複製はアセットのみ。
            _menus.Menu(MenuIds.ContentBrowserContextMenu)
                .Section("Create")
                    // 作成系はグリッド(現在フォルダ)でのみ。New Asset はフォルダ選択中は出さない。
                    .Add("ContentBrowser.NewFolder", isVisible: c => c.InGrid())
                    .AddSubMenu("ContentBrowser.NewAsset", "ContentBrowser.NewAssetMenu", "New Asset",
                        isVisible: c => c.InGrid() && !c.AnyFolder())
                .Section("Favorite")
                    .Add("ContentBrowser.ToggleFavorite", isVisible: c => c.HasSelection())
                .Section("Asset")
                    .Add("ContentBrowser.Save", isVisible: c => c.AnyDirty())     // 未保存があるときだけ
                    .Add("ContentBrowser.Rename", isVisible: c => c.IsSingle())   // 単一選択のみ
                    .Add("ContentBrowser.Duplicate", isVisible: c => c.AllAssets()) // アセットのみ
                    .Add("ContentBrowser.Reimport", isVisible: c => c.AnyAsset())
                    .Add("ContentBrowser.Delete", isVisible: c => c.HasSelection())
                .Section("Navigate")
                    .Add("ContentBrowser.ShowInExplorer", isVisible: c => c.HasSelection() || c.InGrid())
                .Section("Debug")
                    .Add("ContentBrowser.ForceCookDebug", isVisible: c => c.AnyAsset())
                    .Add("ContentBrowser.ShowHeaderJson", isVisible: c => c.AnyAsset());
        }

        // 保存は非同期。コマンド実行は同期なので fire-and-forget し、失敗はログのみ(UI はブロックしない)。
        private async Task SaveAssetAsync(Asset asset)
        {
            try
            {
                await _assetManager.SaveAsync(asset);
            }
            catch (Exception ex)
            {
                System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Save failed: {ex}");
            }
        }

        /// <summary>選択アイテム（アセットタイル or フォルダツリー）から仮想パスを取り出す。</summary>
        private static string? GetVirtualPath(object o) => o switch
        {
            AssetViewItem a => a.VirtualPath,
            TreeItem t => t.Path,
            _ => null,
        };

        private void ShowInExplorer(CommandContext ctx)
        {
            // Windows シェル API 直叩き(WindowsExplorer.Reveal は windows 専用)。エディタは Windows 前提だが
            // CA1416 を満たすため明示的にガードする。
            if (!OperatingSystem.IsWindows())
            {
                return;
            }
            // explorer.exe を Process.Start すると所有プロセスが残ることがあるため、Windows シェル API を直接呼ぶ。
            bool revealedAny = false;
            foreach (object selected in ctx.Selection)
            {
                string? virtualPath = GetVirtualPath(selected);
                if (virtualPath == null ||
                    !_mount.TryResolve(virtualPath, out string real) ||
                    string.IsNullOrEmpty(real))
                {
                    continue;
                }
                WindowsExplorer.Reveal(real);
                revealedAny = true;
            }

            // 選択無し(空き領域メニュー)→ 現在表示中フォルダを開く。
            if (!revealedAny && CurrentFolderReal() is { } folderReal)
            {
                WindowsExplorer.Reveal(folderReal);
            }
        }

        // 現在表示中フォルダの実パス(解決できなければ null)。
        private string? CurrentFolderReal()
        {
            if (_assets.CurrentFolder is { } virtualFolder
                && _mount.TryResolve(virtualFolder, out string real)
                && !string.IsNullOrEmpty(real))
            {
                return real;
            }
            return null;
        }

        // 選択アセットの実ファイルから ZNAS ヘッダを読み、JSON で表示するデバッグ機能。
        private void ShowHeaderJson(CommandContext ctx)
        {
            object? selected = ctx.Selection.FirstOrDefault(o => o is AssetViewItem { IsFolder: false } && GetVirtualPath(o) != null);
            if (selected == null
                || GetVirtualPath(selected) is not { } virtualPath
                || !_mount.TryResolve(virtualPath, out string real)
                || string.IsNullOrEmpty(real))
            {
                return;
            }

            JsonViewerWindow.Show(Owner, $"Asset Header — {Path.GetFileName(real)}", BuildHeaderJson(real));
        }

        private void ForceCookDebug(CommandContext ctx)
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

            JsonViewerWindow.Show(Owner, "Force Cook Debug", BuildForceCookDebugJson(virtualPaths));
        }

        private string BuildForceCookDebugJson(IReadOnlyList<string> virtualPaths)
        {
            var options = new JsonSerializerOptions { WriteIndented = true };
            string outputDirectory = EditorPaths.SavedSubDir("CookDebug");

            object[] results = virtualPaths.Select(virtualPath => BuildForceCookDebugEntry(
                virtualPath,
                outputDirectory,
                _mount,
                _typeRegistry,
                _assetManager)).ToArray();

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
            IContentMount mount,
            IAssetTypeRegistry? typeRegistry,
            IAssetManager? assetManager)
        {
            if (!mount.TryResolve(virtualPath, out string realPath)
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

            // 出力先はドライバ=ここが決める。in-proc は OutputPath へ書き、外部はこのコマンドを返す(本デバッグは起動しない)。
            string outputPath = Path.Combine(outputDirectory, Path.GetFileNameWithoutExtension(realPath) + ".cooked");
            Directory.CreateDirectory(outputDirectory);
            var context = new AssetCookContext
            {
                AssetFilePath = realPath,
                OutputPath = outputPath,
                Options = descriptor.Cooker.CreateDefaultOptions(),
            };

            if (descriptor.Cooker is IExternalAssetCooker external)
            {
                ExternalCookCommand cmd = external.BuildCommand(context);
                return new
                {
                    virtualPath,
                    realPath,
                    assetId = header.AssetId.ToString(),
                    assetType = assetType.FullName,
                    cookKind = "external",
                    tool = cmd.ExecutablePath,
                    arguments = cmd.Arguments,
                    outputPath,
                    success = true,
                    note = "External cook command (not executed by this debug endpoint).",
                };
            }
            if (descriptor.Cooker is not IInProcessAssetCooker inProcess)
            {
                return new
                {
                    virtualPath,
                    realPath,
                    assetId = header.AssetId.ToString(),
                    assetType = assetType.FullName,
                    success = false,
                    errors = new[] { "Cooker implements neither in-process nor external." },
                };
            }

            AssetCookResult cookResult = inProcess.Cook(context);

            return new
            {
                virtualPath,
                realPath,
                assetId = header.AssetId.ToString(),
                assetType = assetType.FullName,
                cookKind = "in-process",
                outputPath,
                outputBytes = File.Exists(outputPath) ? new FileInfo(outputPath).Length : 0,
                success = cookResult.Success,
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
                    imports = header.Imports
                        .Where(i => i.Kind != AssetRefKind.Soft)
                        .Select(i => i.Id.ToString()).ToArray(),
                    softReferences = header.Imports
                        .Where(i => i.Kind == AssetRefKind.Soft)
                        .Select(i => i.Id.ToString()).ToArray(),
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
