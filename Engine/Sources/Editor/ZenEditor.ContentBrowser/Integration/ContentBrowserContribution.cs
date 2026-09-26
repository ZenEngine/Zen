using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.AssetTools;
using ZenEditor.AssetTools.Dialogs;
using ZenEditor.ContentBrowser.Services;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.ContentBrowser.Integration
{
    /// <summary>
    /// コンテンツブラウザのコマンド(新規フォルダ/リネーム/再インポート/削除/お気に入り/デバッグ)、
    /// ショートカット、右クリックメニューを登録する。レジストリは ctor 注入(locator なし)。
    /// ペインは複数開けるので VM は持たず、対象は <see cref="CommandContext.Source"/>(フォーカス/右クリック元の
    /// <see cref="AssetViewModel"/> / <see cref="DirectoryTreeViewModel"/>)から辿る。Source が無い経路
    /// (メニューバー等)だけ台帳のアクティブペインへ落とす。
    /// </summary>
    internal sealed class ContentBrowserContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly ContentBrowserPaneRegistry _panes;
        private readonly FavoritesStore _favorites;
        private readonly IAssetTypeRegistry _typeRegistry;
        private readonly IAssetManager _assetManager;
        private readonly IContentMount _mount;
        private readonly AssetDeleteGuard _deleteGuard;
        private readonly AssetReferenceReplacer _referenceReplacer;
        private readonly IAssetRegistry _registry;
        private readonly IContentBrowserNavigator _navigator;
        private readonly IShellService? _shell; // OS シェル連携(未登録なら Show in Explorer は無効)
        private readonly IThumbnailService? _thumbnails; // 削除ダイアログの参照元一覧のサムネ(無くても動く)

        public ContentBrowserContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            ContentBrowserPaneRegistry panes,
            FavoritesStore favorites,
            IAssetTypeRegistry typeRegistry,
            IAssetManager assetManager,
            IContentMount mount,
            AssetDeleteGuard deleteGuard,
            AssetReferenceReplacer referenceReplacer,
            IAssetRegistry registry,
            IContentBrowserNavigator navigator,
            IShellService? shell = null,
            IThumbnailService? thumbnails = null)
        {
            _shell = shell;
            _thumbnails = thumbnails;
            _referenceReplacer = referenceReplacer;
            _registry = registry;
            _navigator = navigator;
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _panes = panes;
            _favorites = favorites;
            _typeRegistry = typeRegistry;
            _assetManager = assetManager;
            _mount = mount;
            _deleteGuard = deleteGuard;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        // ===== 対象ペインの解決(Source 優先 → アクティブペイン) =====

        /// <summary>コマンドの発生元(フォーカス/右クリック)が属する Content Browser ペイン。無ければアクティブペイン。</summary>
        private ContentBrowserViewModel? BrowserOf(CommandContext ctx) => ctx.Source switch
        {
            ContentBrowserViewModel b => b,
            AssetViewModel a => a.Owner ?? ActivePane,
            DirectoryTreeViewModel t => t.Owner ?? ActivePane,
            _ => ActivePane,
        };

        private ContentBrowserViewModel? ActivePane => _panes.Active as ContentBrowserViewModel;

        /// <summary>発生元ペインのアセットグリッド(作成/リネーム/開く等の実体)。</summary>
        private AssetViewModel? AssetsOf(CommandContext ctx) => ctx.Source switch
        {
            AssetViewModel a => a,
            _ => BrowserOf(ctx)?.AssetViewModel,
        };

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.NewFolder",
                Title = "New Folder",
                Category = "Content Browser",
                Execute = ctx => AssetsOf(ctx)?.CreateFolderCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ShowInExplorer",
                Title = "Show in Explorer",
                Category = "Content Browser",
                // 選択があればそれを、無ければ現在フォルダを開く(空き領域メニュー対応)。
                CanExecute = ctx => ctx.Selection.Any(o => GetVirtualPath(o) != null) || CurrentFolderReal(ctx) != null,
                Execute = ShowInExplorer,
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Rename",
                Title = "Rename",
                Category = "Content Browser",
                CanExecute = ctx => AssetsOf(ctx)?.CanRenameSelected ?? false,
                Execute = ctx => AssetsOf(ctx)?.BeginRenameSelected(),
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
                Execute = ctx => _ = AssetsOf(ctx)?.ReimportSelectedAsync(),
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
                // 被参照ガード付き(非同期)。ダイアログ中はモーダルなので fire-and-forget でよい。
                Execute = ctx => _ = DeleteWithGuardAsync(ctx.Source),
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

            // 検索結果・お気に入り等「今見ている場所≠所在フォルダ」の文脈から、所在フォルダへ移動して
            // 選択する(アセット参照行/ReferenceViewer の Reveal と同じ到達点)。
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.ShowInContentBrowser",
                Title = "Show in Content Browser",
                Category = "Content Browser",
                CanExecute = ctx => ctx.Selection.OfType<AssetViewItem>().Any(i => !i.IsFolder),
                Execute = ctx =>
                {
                    if (ctx.Selection.OfType<AssetViewItem>().FirstOrDefault(i => !i.IsFolder) is { } item)
                    {
                        // 右クリックはフォーカスを移さないので、発生元ペインを優先(台帳のアクティブは最後の手段)。
                        ContentBrowserViewModel? target = BrowserOf(ctx);
                        if (target != null)
                        {
                            target.RevealAsset(item.VirtualPath);
                        }
                        else
                        {
                            _navigator.RevealAsset(item.VirtualPath);
                        }
                    }
                },
            });

            // Enter: 選択を開く(フォルダ 1 件なら移動、アセットはダブルクリックと同経路でエディタを開く)。
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.Open",
                Title = "Open",
                Category = "Content Browser",
                CanExecute = ctx => ctx.InGrid() && ctx.HasSelection(),
                Execute = ctx =>
                {
                    AssetViewModel? assets = AssetsOf(ctx);
                    if (assets == null)
                    {
                        return;
                    }
                    var items = ctx.Selection.OfType<AssetViewItem>().ToList();
                    if (items.Count == 1 && items[0].IsFolder)
                    {
                        _ = assets.ActivateItemAsync(items[0]);
                        return;
                    }
                    foreach (AssetViewItem item in items.Where(i => !i.IsFolder))
                    {
                        _ = assets.ActivateItemAsync(item);
                    }
                },
            });
            // Backspace / Alt+Up: 親フォルダへ(Explorer と同じ)。
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.GoUp",
                Title = "Go Up",
                Category = "Content Browser",
                Execute = ctx => BrowserOf(ctx)?.NavigateUp(),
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
                Chord = new KeyChord(ModKeys.None, "Enter"),
                CommandId = "ContentBrowser.Open",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Back"),
                CommandId = "ContentBrowser.GoUp",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "ContentBrowser",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Alt, "Up"),
                CommandId = "ContentBrowser.GoUp",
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

            // "New Asset" サブメニューは**開いた時**に現在の作成可能型(Factory 持ち)を列挙する動的メニュー。
            // Contribute 時に列挙しないので、型を登録するモジュール(Material/Prefab 等)との登録順に依存しない
            // (旧: Contribute 時ループ → ContentBrowser を型登録モジュールより後に置く順序制約が要った)。
            _menus.RegisterDynamicMenu("ContentBrowser.NewAssetMenu", _ =>
                _typeRegistry.CreatableTypes
                    .OrderBy(d => d.DisplayName)
                    .Select(descriptor => new MenuItemEntry
                    {
                        Id = "ContentBrowser.Create." + (descriptor.Type.FullName ?? descriptor.Type.Name),
                        Label = descriptor.DisplayName,
                        Execute = ctx => { System.Threading.Tasks.Task<string?>? fireAndForget = AssetsOf(ctx)?.CreateAssetAsync(descriptor); }, // 対話を挟むので非同期(結果はステータス行へ) // 発生元グリッド(現在フォルダ)に作る
                    }));

            // 右クリックメニューは選択状態で項目を出し分ける(配置レベルの表示可否 = IsVisible)。
            // 述語は ContentSelection の拡張メソッドに集約(選択に応じた表示可否の判定)。
            // 例: フォルダ選択時は「New Asset」を出さない / リネームは単一選択時のみ / 複製はアセットのみ。
            // 見出し(UE と同じく区切り線の位置にカテゴリ名)。同じセクションへ足す他モジュールの項目も同じ見出しの下に入る。
            _menus.Menu(MenuIds.ContentBrowserContextMenu)
                .Section("Create").Title("Create")
                    // 作成系はグリッド(現在フォルダ)でのみ。New Asset はフォルダ選択中は出さない。
                    .Add("ContentBrowser.NewFolder", isVisible: c => c.InGrid())
                    .AddSubMenu("ContentBrowser.NewAsset", "ContentBrowser.NewAssetMenu", "New Asset",
                        isVisible: c => c.InGrid() && !c.AnyFolder())
                .Section("Favorite").Title("Favorites")
                    .Add("ContentBrowser.ToggleFavorite", isVisible: c => c.HasSelection())
                .Section("Asset").Title("Asset Actions")
                    .Add("ContentBrowser.Save", isVisible: c => c.AnyDirty())     // 未保存があるときだけ
                    .Add("ContentBrowser.Rename", isVisible: c => c.IsSingle())   // 単一選択のみ
                    .Add("ContentBrowser.Duplicate", isVisible: c => c.AllAssets()) // アセットのみ
                    .Add("ContentBrowser.Reimport", isVisible: c => c.AnyAsset())
                    .Add("ContentBrowser.Delete", isVisible: c => c.HasSelection())
                .Section("Navigate").Title("Navigate")
                    .Add("ContentBrowser.ShowInContentBrowser", isVisible: c => c.AnyAsset())
                    .Add("ContentBrowser.ShowInExplorer", isVisible: c => c.HasSelection() || c.InGrid())
                .Section("Debug").Title("Debug")
                    .Add("ContentBrowser.ForceCookDebug", isVisible: c => c.AnyAsset())
                    .Add("ContentBrowser.ShowHeaderJson", isVisible: c => c.AnyAsset());
        }

        // ===== 削除(被参照ガード) =====

        /// <summary>
        /// 削除の前に、対象(アセット / フォルダ配下)を<b>参照しているアセットが残っていないか</b>を索引に
        /// 問い合わせる。参照が残っていれば 3 択ダイアログ(既定 = キャンセル):
        ///   参照を置換して削除(<see cref="AssetReferenceReplacer"/> で参照元を書き換えてから削除)/
        ///   強制削除(壊れた参照はリファレンスビューアで Missing として追える)/ キャンセル。
        /// 参照ゼロなら従来どおり即削除。判定はサービス(<see cref="AssetDeleteGuard"/>)、ここはダイアログとの橋のみ。
        /// </summary>
        private async Task DeleteWithGuardAsync(object? source)
        {
            // 対象の収集: グリッド = アセット + フォルダ / フォルダツリー = フォルダ(中身ごと)。
            var assetIds = new List<AssetId>();
            var folders = new List<string>();
            switch (source)
            {
                case AssetViewModel grid:
                    foreach (object o in grid.GetSelectedItems())
                    {
                        if (o is not AssetViewItem { IsPendingCreate: false } item)
                        {
                            continue; // 未確定の仮アイテムはディスクに無い(ガード不要)
                        }
                        if (item.IsFolder)
                        {
                            folders.Add(item.VirtualPath);
                        }
                        else if (item.AssetId.IsValid)
                        {
                            assetIds.Add(item.AssetId);
                        }
                    }
                    break;
                case DirectoryTreeViewModel tree:
                    // ルート(Parent == null)は削除対象にならない(DeletableFolders と同じ規約)。
                    folders.AddRange(tree.GetSelectedItems().OfType<TreeItem>()
                        .Where(t => t.Parent != null)
                        .Select(t => t.Path));
                    break;
                default:
                    return;
            }

            AssetDeleteGuard.Result check;
            try
            {
                check = await _deleteGuard.CheckAsync(assetIds, folders);
            }
            catch (Exception ex)
            {
                // 索引が読めない等でガードが失敗しても、削除機能そのものは殺さない(従来挙動へフォールバック)。
                System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Delete guard failed: {ex}");
                check = AssetDeleteGuard.Result.None;
            }

            if (check.HasReferences)
            {
                DeleteAssetsDecision decision =
                    await DeleteAssetsDialog.ShowAsync(Owner, check, _registry, _typeRegistry, _thumbnails);
                switch (decision.Choice)
                {
                    case DeleteAssetsChoice.Cancel:
                        return;
                    case DeleteAssetsChoice.ReplaceReferences:
                        if (!await ReplaceReferencesAsync(check, decision.Replacement))
                        {
                            return;
                        }
                        break;
                    case DeleteAssetsChoice.ForceDelete:
                        break;
                }
            }

            switch (source)
            {
                case AssetViewModel grid: grid.DeleteSelected(); break;
                case DirectoryTreeViewModel tree: tree.DeleteSelected(); break;
            }
        }

        /// <summary>
        /// 削除対象への参照を <paramref name="replacement"/> へ付け替える。全件付け替えられれば true。
        /// 一部が付け替えられなかった(未保存編集・ネイティブ payload 等)ときは、その一覧を出して
        /// 「参照を残したまま削除するか」を再確認する(既定 = キャンセル)。
        /// </summary>
        private async Task<bool> ReplaceReferencesAsync(AssetDeleteGuard.Result check, AssetId replacement)
        {
            if (!replacement.IsValid)
            {
                return false;
            }
            var map = new Dictionary<AssetId, AssetId>();
            foreach (AssetRecord target in check.Targets)
            {
                map[target.AssetId] = replacement;
            }
            AssetReferenceReplacer.Result result;
            try
            {
                result = await _referenceReplacer.ReplaceAsync(
                    map, check.Referencers.Select(r => r.AssetId).ToArray());
            }
            catch (Exception ex)
            {
                System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Replace references failed: {ex}");
                return await ConfirmDialog.ShowAsync(
                    Owner, "Delete Assets",
                    "参照の置換に失敗しました:\n" + ex.Message + "\n\n参照を残したまま削除しますか?",
                    okLabel: "強制削除");
            }
            if (result.AllReplaced)
            {
                return true;
            }
            const int MaxListed = 5;
            string list = string.Join("\n", result.SkippedReferencers.Take(MaxListed)
                .Select(s => "  ・" + s.Path + " — " + s.Reason));
            int rest = result.SkippedReferencers.Count - MaxListed;
            if (rest > 0)
            {
                list += "\n  ・…他 " + rest + " 件";
            }
            return await ConfirmDialog.ShowAsync(
                Owner, "Delete Assets",
                result.Rewritten.Count + " 件の参照を置換しましたが、次の " + result.SkippedReferencers.Count
                + " 件は置換できませんでした:\n" + list + "\n\nこれらの参照は壊れたまま残ります。削除しますか?",
                okLabel: "強制削除");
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
            // OS シェル連携はプラットフォーム実装(IShellService)。未登録(非 Windows/ヘッドレス)なら何もしない。
            if (_shell == null)
            {
                return;
            }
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
                _shell.Reveal(real);
                revealedAny = true;
            }

            // 選択無し(空き領域メニュー)→ 現在表示中フォルダを開く。
            if (!revealedAny && CurrentFolderReal(ctx) is { } folderReal)
            {
                _shell.Reveal(folderReal);
            }
        }

        // 発生元ペインの現在表示中フォルダの実パス(解決できなければ null)。
        private string? CurrentFolderReal(CommandContext ctx)
        {
            if (AssetsOf(ctx)?.CurrentFolder is { } virtualFolder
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

            JsonViewer.Show($"Asset Header — {Path.GetFileName(real)}", BuildHeaderJson(real));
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

            JsonViewer.Show("Force Cook Debug", BuildForceCookDebugJson(virtualPaths));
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
