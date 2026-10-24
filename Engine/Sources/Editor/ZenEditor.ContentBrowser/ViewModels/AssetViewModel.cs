using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.ContentBrowser.Services;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Mvvm;

namespace ZenEditor.ContentBrowser.ViewModels
{
    public delegate void CreateFolderHandler();

    /// <summary>
    /// 右側のアセットグリッド。<see cref="ContentSourceRegistry"/> を読みの単一の真実にし、変異(作成/リネーム/
    /// インポート)は <see cref="IAssetRegistry"/>、お気に入りは <see cref="FavoritesStore"/> へ。検索は索引の高速走査。
    /// </summary>
    public sealed partial class AssetViewModel : ObservableObject, IDisposable, ISelectionSource
    {
        /// <summary>このグリッドを所有する Content Browser ペイン(コマンドが親へ辿るため)。</summary>
        public ContentBrowserViewModel? Owner { get; internal set; }

        public BulkObservableCollection<AssetViewItem> FilteredAssetItems { get; } = new();
        private readonly List<AssetViewItem> _sourceItems = new();
        public ObservableCollection<AssetViewItem> SelectedItems { get; } = new();

        /// <summary>型フィルタ popup の選択肢(登録済みアセット型)。未選択=全表示。</summary>
        public ObservableCollection<AssetTypeFilterOption> TypeFilters { get; } = new();

        private string _filterText = string.Empty;
        private string _currentFolder = "/";
        private CancellationTokenSource? _searchCts;

        private const int SearchDebounceMs = 250;

        private readonly IAssetTypeRegistry _assetTypeRegistry;
        private readonly IAssetImporterRegistry _assetImporterRegistry;
        private readonly IContentStore _contentStore;   // ツリー列挙/検索/存在判定
        private readonly IAssetRegistry _assetRegistry;  // アセットメタ(id/型)
        private readonly IAssetManager _assetManager;    // dirty(未保存編集)状態の問い合わせ/購読
        private readonly IAssetImportService _importService;
        private readonly IAssetTools _assetTools;
        private readonly ContentSourceRegistry _sources;
        private readonly IAssetEditorService _assetEditorService;
        private readonly FavoritesStore _favorites;
        private readonly IContentMount _mount;            // 仮想パス → 実ファイルパス(エクスプローラ表示等)
        private readonly IThumbnailService _thumbnails;   // AssetId → サムネ(アプリ共有・LRU)
        private readonly IThumbnailGenerationService? _thumbnailGeneration; // 未保持タイルの自動生成要求(null = ヘッドレス/テスト)
        private readonly ILogService _log;                // 開く失敗等を Output Log へ(Debug 出力は見えない)

        internal event CreateFolderHandler CreateFolderHandler = delegate { };
        public event Action<string> FolderNavigated = delegate { };
        internal event Action FolderStructureChanged = delegate { };

        /// <summary>指定アイテムを可視域へスクロールしてほしい(View が購読して ScrollIntoView する)。</summary>
        public event Action<AssetViewItem>? ScrollToItemRequested;

        /// <summary>
        /// 現在フォルダ内の指定アセット(仮想パス)を選択し、View へスクロール要求を出す。フォルダ移動は
        /// 呼び出し側(ContentBrowserViewModel.RevealAsset)が済ませている前提。見つからなければ何もしない。
        /// </summary>
        public void RevealItem(string virtualPath)
        {
            if (_sourceItems.FirstOrDefault(i => i.VirtualPath == virtualPath) is { } item)
            {
                SelectedItems.Clear();
                SelectedItems.Add(item);
                ScrollToItemRequested?.Invoke(item);
            }
        }

        [ObservableProperty]
        public partial string StatusText { get; set; } = string.Empty;

        /// <summary>
        /// 表示形式(false = タイル / true = リスト)。リストの行は共有の <see cref="ZenEditor.AssetTools.Controls.AssetRow"/>
        /// = 詳細パネルのアセットピッカーと同じ見た目。
        /// </summary>
        [ObservableProperty]
        public partial bool IsListView { get; set; }

        /// <summary>サムネイルの大きさ(タイルの画像・タイル寸法・リストの行の画像がこれに従う)。</summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(TileImageSize), nameof(TileWidth), nameof(TileHeight), nameof(RowIconSize),
            nameof(IsSmallThumbnails), nameof(IsMediumThumbnails), nameof(IsLargeThumbnails), nameof(IsHugeThumbnails))]
        public partial AssetThumbnailSize ThumbnailSize { get; set; } = AssetThumbnailSize.Medium;

        /// <summary>タイルの画像(px)。</summary>
        public double TileImageSize => ThumbnailSize switch
        {
            AssetThumbnailSize.Small => 48,
            AssetThumbnailSize.Large => 128,
            AssetThumbnailSize.Huge => 192,
            _ => 80,
        };

        /// <summary>タイルの幅 = 画像 + カードの余白。</summary>
        public double TileWidth => TileImageSize + 16;

        /// <summary>タイルの高さ = 画像 + 名前 2 行 + 余白。</summary>
        public double TileHeight => TileImageSize + 80;

        /// <summary>リストの行の画像(px。共有の行 AssetRow の標準は中 = 32)。</summary>
        public double RowIconSize => ThumbnailSize switch
        {
            AssetThumbnailSize.Small => 24,
            AssetThumbnailSize.Large => 48,
            AssetThumbnailSize.Huge => 64,
            _ => 32,
        };

        public bool IsSmallThumbnails => ThumbnailSize == AssetThumbnailSize.Small;
        public bool IsMediumThumbnails => ThumbnailSize == AssetThumbnailSize.Medium;
        public bool IsLargeThumbnails => ThumbnailSize == AssetThumbnailSize.Large;
        public bool IsHugeThumbnails => ThumbnailSize == AssetThumbnailSize.Huge;

        [CommunityToolkit.Mvvm.Input.RelayCommand]
        private void ShowTiles() => IsListView = false;

        [CommunityToolkit.Mvvm.Input.RelayCommand]
        private void ShowList() => IsListView = true;

        [CommunityToolkit.Mvvm.Input.RelayCommand]
        private void SetThumbnailSize(AssetThumbnailSize size) => ThumbnailSize = size;

        // 表示設定は見る人ごとの好み = ユーザー層に保存し、次に開いたときも同じ見た目にする。
        private readonly ZenEditor.Settings.IConfigService? _config;
        private bool _loadingViewSettings;

        partial void OnIsListViewChanged(bool value) => SaveViewSettings();

        partial void OnThumbnailSizeChanged(AssetThumbnailSize value) => SaveViewSettings();

        private void LoadViewSettings()
        {
            if (_config == null)
            {
                return;
            }
            ContentBrowserViewSettings settings = _config.Load<ContentBrowserViewSettings>();
            _loadingViewSettings = true;
            try
            {
                IsListView = settings.IsListView;
                ThumbnailSize = settings.ThumbnailSize;
            }
            finally
            {
                _loadingViewSettings = false;
            }
        }

        private void SaveViewSettings()
        {
            if (_config == null || _loadingViewSettings)
            {
                return;
            }
            _config.Save(new ContentBrowserViewSettings { IsListView = IsListView, ThumbnailSize = ThumbnailSize });
        }

        public AssetViewModel(
            IAssetTypeRegistry assetTypeRegistry,
            IAssetImporterRegistry assetImporterRegistry,
            IContentStore contentStore,
            IAssetRegistry assetRegistry,
            IAssetImportService importService,
            IAssetTools assetTools,
            ContentSourceRegistry sources,
            IAssetEditorService assetEditorService,
            FavoritesStore favorites,
            IContentMount mount,
            IAssetManager assetManager,
            IThumbnailService thumbnails,
            ILogService log,
            IEnumerable<IContentDropHandler>? dropHandlers = null,
            IThumbnailGenerationService? thumbnailGeneration = null,
            IImportOptionsPrompt? importPrompt = null,
            ZenEditor.Settings.IConfigService? config = null)
        {
            _log = log;
            _config = config;
            LoadViewSettings();
            // インポート設定ダイアログ。エディタ本体が登録する。未登録(テスト/ヘッドレス)は無対話で既定/記録済み設定。
            _importPrompt = importPrompt ?? HeadlessImportOptionsPrompt.Instance;
            _dropHandlers = dropHandlers?.ToArray() ?? Array.Empty<IContentDropHandler>();
            _assetTypeRegistry = assetTypeRegistry;
            _assetImporterRegistry = assetImporterRegistry;
            _contentStore = contentStore;
            _assetRegistry = assetRegistry;
            _assetManager = assetManager;
            _importService = importService;
            _assetTools = assetTools;
            _sources = sources;
            _assetEditorService = assetEditorService;
            _favorites = favorites;
            _mount = mount;
            _thumbnails = thumbnails;
            _thumbnailGeneration = thumbnailGeneration;

            SelectedItems.CollectionChanged += (_, _) => StatusText = GetAssetCountText();
            // スキャン完了 / 監視増分・削除 / お気に入り変更で、現在フォルダの一覧を取り直す。
            _sources.Changed += OnSourcesChanged;
            // 未保存編集マーク(*)の同期。truth は AssetManager(編集セッション由来)。表示は item.IsDirty キャッシュ。
            _assetManager.DirtyChanged += OnAssetDirtyChanged;
            // サムネイル無効化(ランタイム生成の後書き等)→ 該当タイルだけ再取得(全再構築しない)。
            _thumbnails.Invalidated += OnThumbnailInvalidated;
            StatusText = GetAssetCountText();

            RefreshTypeFilters();
        }

        /// <summary>
        /// 型フィルタの選択肢を登録済みアセット型から作り直す(チェック状態は TypeId で引き継ぐ)。
        /// 型登録は各モジュールの Contribute()(= この VM の構築より後)やプラグインで増えるので、
        /// ctor 一発ではなく popup を開くたびに View から呼んで同期する。
        /// </summary>
        public void RefreshTypeFilters()
        {
            var selected = TypeFilters.Where(f => f.IsSelected).Select(f => f.TypeId).ToHashSet();
            TypeFilters.Clear();
            foreach (AssetTypeDescriptor descriptor in _assetTypeRegistry.Types.OrderBy(d => d.DisplayName))
            {
                AssetTypeId typeId = AssetTypeId.Of(descriptor.Type);
                TypeFilters.Add(new AssetTypeFilterOption(descriptor.DisplayName, typeId, UpdateView)
                {
                    IsSelected = selected.Contains(typeId),
                });
            }
        }

        // ===== 型カラー(タイル下部バー) =====

        // TypeId → バー色。対応表は AssetTypeColors(詳細パネル/ピッカーと共有)。未登録型・色未指定は中立グレー。
        private static readonly Avalonia.Media.IBrush NeutralTypeBrush =
            new Avalonia.Media.Immutable.ImmutableSolidColorBrush(Avalonia.Media.Color.Parse("#8A8F98"));

        private Avalonia.Media.IBrush GetTypeBrush(AssetTypeId typeId) =>
            ZenEditor.AssetTools.AssetTypeColors.Resolve(_assetTypeRegistry, typeId) ?? NeutralTypeBrush;

        /// <summary>1つでも型が選択されているか(=フィルタ有効)。</summary>
        public bool HasTypeFilter => TypeFilters.Any(f => f.IsSelected);

        [RelayCommand]
        private void ClearTypeFilter()
        {
            foreach (AssetTypeFilterOption f in TypeFilters)
            {
                f.IsSelected = false; // OnIsSelectedChanged → UpdateView
            }
        }

        // 現在チェックされている型 ID 集合(UpdateView の先頭で更新)。
        private readonly HashSet<AssetTypeId> _activeTypeFilter = new();

        private void RecomputeActiveTypeFilter()
        {
            _activeTypeFilter.Clear();
            foreach (AssetTypeFilterOption f in TypeFilters)
            {
                if (f.IsSelected)
                {
                    _activeTypeFilter.Add(f.TypeId);
                }
            }
        }

        /// <summary>
        /// 型フィルタ通過判定(純関数)。<b>チェックした型だけを表示</b>する。
        /// <paramref name="selectedTypeIds"/> が空(=何もチェック無し)のときは<b>すべて表示</b>。フォルダは常に表示。
        /// </summary>
        public static bool PassesTypeFilter(
            IReadOnlySet<AssetTypeId> selectedTypeIds, bool isFolder, AssetTypeId itemTypeId) =>
            isFolder || selectedTypeIds.Count == 0 || selectedTypeIds.Contains(itemTypeId);

        private bool PassesTypeFilter(AssetViewItem item) =>
            PassesTypeFilter(_activeTypeFilter, item.IsFolder, item.TypeId);

        private bool _refreshQueued;

        // ソース変更通知。<paramref name="changedFolder"/> は影響を受けた仮想フォルダ(null=範囲不明)。
        // 現在表示中のフォルダに関係しない変更(別フォルダへの大量インポート増分等)は無視し、
        // 関係する変更のバーストは 1 UI tick に畳んで 1 回だけ取り直す。
        private void OnSourcesChanged(string? changedFolder)
        {
            // 検索/フィルタ中・インライン編集中は取り込まない(従来どおり)。
            if (!string.IsNullOrWhiteSpace(_filterText) || _sourceItems.Any(i => i.IsEditing))
            {
                return;
            }
            // 範囲が分かっていて現在フォルダ以外なら無視(無関係な全再構築を避ける)。null=範囲不明→取り込む。
            if (changedFolder != null && !string.Equals(changedFolder, _currentFolder, StringComparison.Ordinal))
            {
                return;
            }
            ScheduleRefresh();
        }

        // 現在フォルダの取り直しを 1 UI tick 分だけ合体させる。Background 優先度で投げることで、
        // 先行する監視増分(通常優先度の Post)がすべて捌けてから 1 回だけ走る=バーストが 1 回に畳まれる。
        private void ScheduleRefresh()
        {
            if (_refreshQueued)
            {
                return;
            }
            _refreshQueued = true;
            Dispatcher.UIThread.Post(
                () =>
                {
                    _refreshQueued = false;
                    // 畳んでいる間にフィルタ/編集へ移っていたら取り込まない。
                    if (!string.IsNullOrWhiteSpace(_filterText) || _sourceItems.Any(i => i.IsEditing))
                    {
                        return;
                    }
                    var selectedPaths = SelectedItems.Select(i => i.VirtualPath).ToHashSet(StringComparer.Ordinal);
                    RefreshSourceItems(_currentFolder);
                    foreach (AssetViewItem item in _sourceItems.Where(i => selectedPaths.Contains(i.VirtualPath)))
                    {
                        SelectedItems.Add(item);
                    }
                },
                DispatcherPriority.Background);
        }

        public async Task ActivateItemAsync(AssetViewItem item)
        {
            if (item.IsFolder)
            {
                FolderNavigated.Invoke(item.VirtualPath);
                return;
            }
            // 型 ID / AssetId は ContentItem が走査時の1回のヘッダ読みから保持済み。ここで再読みも
            // 実パス解決もしない(開く側は AssetId で AssetManager からロードする)。
            // 型 ID を CLR 型へ逆引きしてエディタを振り分ける。ヘッダ型を持たないファイル(.cs 等)は
            // AssetType=null のまま渡し、サービス側の拡張子振り分けが受ける(ここで特別扱いしない)。
            _assetTypeRegistry.TryGetTypeByWireId(item.TypeId, out Type? assetType);
            try
            {
                await _assetEditorService.OpenAssetAsync(new AssetEditorRequest
                {
                    VirtualPath = item.VirtualPath,
                    AssetId = item.AssetId,
                    Extension = Path.GetExtension(item.VirtualPath).ToLowerInvariant(),
                    AssetType = assetType,
                });
            }
            catch (Exception e)
            {
                // 「ダブルクリックしたのに何も起きない」を黙らせない(Debug 出力はユーザーに見えない)。
                _log.Log(LogLevel.Error, $"アセットを開けませんでした: {item.VirtualPath} — {e}", "ContentBrowser");
                throw; // View 側の最終 catch(Debug 出力)へも流す=挙動は従来どおり
            }
        }

        [RelayCommand]
        private void CreateFolder() => CreateFolderHandler.Invoke();

        public void BeginCreateFolder()
        {
            string parent = _currentFolder;
            if (_sources.IsVirtual(parent))
            {
                StatusText = "Cannot create a folder here.";
                return;
            }

            // 実フォルダはまだ作らない。名前確定(Enter)時に作成する仮アイテムを置いてインライン編集する。
            string name = GenerateUniqueFolderName(parent, "NewFolder", excludeName: null);
            var pending = new AssetViewItem(new ContentItem(name, Combine(parent, name), ContentItemKind.Folder))
            {
                IsPendingCreate = true,
            };
            _sourceItems.Add(pending);
            FilteredAssetItems.Add(pending);
            SelectedItems.Clear();
            SelectedItems.Add(pending);
            BeginRename(pending);
        }

        // 仮アイテム(未作成)を一覧から取り除く。OS フォルダは作らない。
        private void RemovePending(AssetViewItem item)
        {
            _sourceItems.Remove(item);
            FilteredAssetItems.Remove(item);
            SelectedItems.Remove(item);
        }

        /// <summary>リネーム可能か(単一選択・編集中でない)。コマンドの CanExecute 用。</summary>
        public bool CanRenameSelected => SelectedItems.Count == 1 && !SelectedItems[0].IsEditing;

        /// <summary>選択中の単一アイテムのインライン リネームを開始する(F2/コンテキストメニュー)。</summary>
        public void BeginRenameSelected()
        {
            if (SelectedItems.Count == 1)
            {
                BeginRename(SelectedItems[0]);
            }
        }

        public void BeginRename(AssetViewItem item)
        {
            string parent = GetParentPath(item.VirtualPath);
            string currentName = PathHelper.GetShortName(item.VirtualPath);
            item.Validator = text => IsValidNameInput(parent, currentName, text);
            item.BeginRename();
        }

        public void OnRenameCommitted(AssetViewItem item)
        {
            if (!item.IsEditing)
            {
                return;
            }
            string typed = item.EditingName;

            // 新規作成中の仮アイテム: ここで初めて OS フォルダを作る。
            if (item.IsPendingCreate)
            {
                string parent = GetParentPath(item.VirtualPath);
                string desired = SanitizeFolderName(typed);
                if (string.IsNullOrEmpty(desired))
                {
                    desired = "NewFolder";
                }
                string finalName = GenerateUniqueFolderName(parent, desired, excludeName: null);
                item.IsPendingCreate = false;
                item.EndEditing();
                RemovePending(item);

                if (_assetTools.CreateFolder(parent, finalName) is { } newPath)
                {
                    RefreshSourceItems(_currentFolder);
                    if (_sourceItems.FirstOrDefault(i => i.VirtualPath == newPath) is { } created)
                    {
                        SelectedItems.Clear();
                        SelectedItems.Add(created);
                    }
                    FolderStructureChanged.Invoke();
                }
                else
                {
                    StatusText = "Cannot create a folder here.";
                }
                return;
            }

            if (item.IsFolder)
            {
                string oldPath = item.VirtualPath;
                string parent = GetParentPath(oldPath);
                string currentName = PathHelper.GetShortName(oldPath);
                string desired = SanitizeFolderName(typed);
                if (string.IsNullOrEmpty(desired))
                {
                    desired = currentName;
                }
                string finalName = GenerateUniqueFolderName(parent, desired, excludeName: currentName);

                if (finalName != currentName && _assetTools.RenameFolder(oldPath, finalName) is { } newPath)
                {
                    item.EndEditing();
                    RefreshSourceItems(_currentFolder);
                    if (_sourceItems.FirstOrDefault(i => i.VirtualPath == newPath) is { } renamed)
                    {
                        SelectedItems.Clear();
                        SelectedItems.Add(renamed);
                    }
                    FolderStructureChanged.Invoke();
                }
                else
                {
                    item.ApplyName(currentName);
                }
                return;
            }

            // アセット改名: ディスク上の .znasset を実改名する(AssetId は不変)。失敗・空なら表示を戻す。
            string clean = SanitizeFolderName(typed);
            if (string.IsNullOrEmpty(clean) || _assetTools.RenameAsset(item.VirtualPath, clean) is not { } newAssetPath)
            {
                item.ApplyName(item.DisplayName);
                return;
            }
            item.EndEditing();
            SelectAfterRefresh(newAssetPath);
        }

        public void OnRenameCancelled(AssetViewItem item)
        {
            item.EndEditing();
            // 新規作成を取り消したら仮アイテムごと破棄(OS フォルダは作らない)。
            if (item.IsPendingCreate)
            {
                item.IsPendingCreate = false;
                RemovePending(item);
            }
        }

        // ===== お気に入り =====

        public bool IsFavorite(string virtualPath) => _favorites.Contains(virtualPath);

        public void ToggleFavorite(AssetViewItem item) => _favorites.Toggle(item.VirtualPath);

        [RelayCommand]
        private void ToggleFavoriteSelected()
        {
            foreach (AssetViewItem item in SelectedItems.ToList())
            {
                _favorites.Toggle(item.VirtualPath);
            }
        }

        // ===== 名前検証 =====

        private bool IsValidNameInput(string parent, string currentName, string text)
        {
            if (string.IsNullOrWhiteSpace(text))
            {
                return false;
            }
            // アセット/フォルダ共通の禁止文字ルール(空白/^// /? 等)。入力中にライブで弾く。
            if (!AssetNaming.IsValid(text))
            {
                return false;
            }
            string trimmed = text.Trim();
            if (trimmed.Length == 0 || trimmed.EndsWith('.'))
            {
                return false;
            }
            if (!string.Equals(trimmed, currentName, StringComparison.OrdinalIgnoreCase))
            {
                foreach (ContentItem f in _sources.GetFolders(parent))
                {
                    if (string.Equals(f.DisplayName, trimmed, StringComparison.OrdinalIgnoreCase))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        private string GenerateUniqueFolderName(string parent, string baseName, string? excludeName)
        {
            var existing = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (ContentItem f in _sources.GetFolders(parent))
            {
                existing.Add(f.DisplayName);
            }
            if (excludeName != null)
            {
                existing.Remove(excludeName);
            }
            if (!existing.Contains(baseName))
            {
                return baseName;
            }
            for (int i = 2; ; i++)
            {
                string candidate = $"{baseName}{i}"; // 空白は禁止なので連番は詰めて付ける(NewFolder2)
                if (!existing.Contains(candidate))
                {
                    return candidate;
                }
            }
        }

        private static string GetParentPath(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i <= 0 ? "/" : virtualPath.Substring(0, i);
        }

        private static string Combine(string parent, string name) =>
            parent == "/" ? "/" + name : parent.TrimEnd('/') + "/" + name;

        // フォルダ名もアセットと同じ禁止文字ルール(空白/^ 等を除去)。末尾ドットも落とす。空になり得る。
        private static string SanitizeFolderName(string name) =>
            AssetNaming.Sanitize(name, string.Empty).TrimEnd('.');

        // ===== 表示 =====

        public void RefreshSourceItems(string folderPath)
        {
            _currentFolder = folderPath;
            _sourceItems.Clear();
            SelectedItems.Clear();
            foreach (ContentItem item in _sources.GetItems(folderPath))
            {
                // サムネは可視化時に遅延読み(ThumbnailLoader)。ここでは先読みしない。
                _sourceItems.Add(new AssetViewItem(item)
                {
                    ThumbnailLoader = LoadThumbnail,
                    TooltipProvider = BuildTooltip,
                    IsDirty = _assetManager.IsDirty(item.AssetId),
                    TypeColor = item.IsFolder ? null : GetTypeBrush(item.TypeId),
                    TypeName = item.IsFolder ? null : ResolveTypeName(item.TypeId),
                });
            }
            UpdateView();
        }

        /// <summary>
        /// ホバー時の簡易情報。名前+型 / 仮想パス / サイズ+更新日時(実ファイルがあるとき)。
        /// タイルの可視化時に 1 回だけ呼ばれ item 側でキャッシュされる(全件の先読みはしない)。
        /// </summary>
        /// <summary>型の表示名(ツールチップ・リスト表示の 2 行目。解けなければ null)。</summary>
        private string? ResolveTypeName(AssetTypeId typeId) =>
            _assetTypeRegistry.TryGetTypeByWireId(typeId, out Type? type) && type != null
                && _assetTypeRegistry.TryGetType(type, out AssetTypeDescriptor descriptor)
                ? descriptor.DisplayName
                : null;

        private string? BuildTooltip(AssetViewItem item)
        {
            if (item.IsPendingCreate)
            {
                return null;
            }
            if (item.IsFolder)
            {
                return item.VirtualPath; // フォルダはパスだけ(件数集計等で IO を増やさない)
            }
            try
            {
                var text = new System.Text.StringBuilder();
                string typeName = item.TypeName ?? ResolveTypeName(item.TypeId) ?? "Unknown";
                text.Append(item.DisplayName).Append(" (").Append(typeName).AppendLine(")");
                text.Append(item.VirtualPath);
                if (_mount.TryResolve(item.VirtualPath, out string real) && System.IO.File.Exists(real))
                {
                    var info = new System.IO.FileInfo(real);
                    text.AppendLine();
                    text.Append(FormatFileSize(info.Length))
                        .Append(" ・ 更新 ")
                        .Append(info.LastWriteTime.ToString("yyyy-MM-dd HH:mm"));
                }
                return text.ToString();
            }
            catch
            {
                return item.VirtualPath; // IO 失敗等でもホバーは落とさない
            }
        }

        private static string FormatFileSize(long bytes) => bytes switch
        {
            >= 1L << 30 => $"{bytes / (double)(1L << 30):F2} GB",
            >= 1L << 20 => $"{bytes / (double)(1L << 20):F2} MB",
            >= 1L << 10 => $"{bytes / (double)(1L << 10):F1} KB",
            _ => $"{bytes} B",
        };

        // アセットのサムネイルを背景で読み、出来たら UI スレッドでアイテムに反映(無ければグリフのまま)。
        private void LoadThumbnail(AssetViewItem item)
        {
            if (item.IsFolder || item.IsPendingCreate || !item.AssetId.IsValid)
            {
                return;
            }
            // 実パス解決はサービス内(AssetId → 索引 → mount)へ集約。
            _ = _thumbnails.GetAsync(item.AssetId).ContinueWith(
                task =>
                {
                    if (task.Status != TaskStatus.RanToCompletion)
                    {
                        return;
                    }
                    if (task.Result is { } bitmap)
                    {
                        Dispatcher.UIThread.Post(() => item.Thumbnail = bitmap);
                    }
                    else if (_thumbnailGeneration is { } gen && gen.CanGenerate(item.TypeId))
                    {
                        // サムネイル未保持 → ランタイム描画で自動生成を要求(セッション内 dedupe は
                        // サービス側)。成功すれば Invalidated → 該当タイルだけ再取得される。
                        // 要求は UI スレッド限定(SceneSync)なのでマーシャリングする。
                        Dispatcher.UIThread.Post(() => gen.Request(item.AssetId, item.TypeId));
                    }
                },
                TaskScheduler.Default);
        }

        /// <summary>選択を解除する(空き領域クリック等)。</summary>
        public void ClearSelection()
        {
            if (SelectedItems.Count > 0)
            {
                SelectedItems.Clear();
            }
        }

        /// <summary>現在表示中(フィルタ後)のアイテムを全選択する(Ctrl+A)。</summary>
        public void SelectAll()
        {
            SelectedItems.Clear();
            foreach (AssetViewItem item in FilteredAssetItems)
            {
                SelectedItems.Add(item);
            }
        }

        public void SetFilter(string? text)
        {
            _filterText = text ?? string.Empty;
            UpdateView();
        }

        private void UpdateView()
        {
            RecomputeActiveTypeFilter();
            _searchCts?.Cancel();
            _searchCts?.Dispose();
            _searchCts = null;

            if (string.IsNullOrWhiteSpace(_filterText))
            {
                FilteredAssetItems.ReplaceAll(SortForDisplay(_sourceItems.Where(PassesTypeFilter)));
                StatusText = GetAssetCountText();
                return;
            }

            // 仮想ロケーション(お気に入り等)は手元の items を名前で絞るだけ。
            if (_sources.IsVirtual(_currentFolder))
            {
                FilteredAssetItems.ReplaceAll(SortForDisplay(_sourceItems.Where(
                    i => PassesTypeFilter(i) && i.DisplayName.Contains(_filterText, StringComparison.OrdinalIgnoreCase))));
                StatusText = GetAssetCountText();
                return;
            }

            var cts = new CancellationTokenSource();
            _searchCts = cts;
            _ = RunSearchAsync(_currentFolder, _filterText, cts.Token);
        }

        // グリッド表示の唯一の並び projection。通常表示・検索結果の両方がここを通す
        // (フォルダ先頭 → 名前の自然順 → パス)。呼び出し側で1回だけ列挙する。
        private static List<AssetViewItem> SortForDisplay(IEnumerable<AssetViewItem> items)
        {
            var list = items.ToList();
            list.Sort(AssetDisplayComparer.Instance);
            return list;
        }

        // 現在地以下を索引で高速検索(デバウンス + バックグラウンド + バッチ + キャンセル)。
        private async Task RunSearchAsync(string scope, string query, CancellationToken token)
        {
            // デバウンス。token を Task.Delay に渡すとキャンセル毎に TaskCanceledException が first-chance で
            // 飛ぶ(打鍵数だけノイズ)。待ち切ってから token を確認する形にして、例外を発生させずに打ち切る。
            await Task.Delay(SearchDebounceMs);
            if (token.IsCancellationRequested)
            {
                return;
            }

            StatusText = "Searching…";

            // 全マッチを背景で「軽量アイテム」として構築(サムネは読まない=可視時に遅延)。
            List<AssetViewItem>? results = await Task.Run(() =>
            {
                var list = new List<AssetViewItem>();
                foreach (string path in _contentStore.Search(query, scope))
                {
                    if (token.IsCancellationRequested)
                    {
                        return null;
                    }
                    bool isFolder = _contentStore.FolderExists(path);
                    if (!isFolder && !path.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                        && !path.EndsWith(".cs", StringComparison.OrdinalIgnoreCase))
                    {
                        continue; // .znasset と .cs(スクリプト)以外のファイルは検索結果に出さない
                    }
                    AssetTypeId typeId = AssetTypeId.None;
                    AssetId assetId = AssetId.Empty;
                    if (!isFolder && _assetRegistry.TryGetAsset(path, out AssetRecord record))
                    {
                        assetId = record.AssetId;
                        typeId = record.TypeId;
                    }
                    var ci = new ContentItem(
                        PathHelper.GetShortName(path), path,
                        isFolder ? ContentItemKind.Folder : ContentItemKind.Asset,
                        isFolder ? null : path,
                        typeId, assetId);
                    var item = new AssetViewItem(ci)
                    {
                        ThumbnailLoader = LoadThumbnail,
                        TooltipProvider = BuildTooltip,
                        IsDirty = _assetManager.IsDirty(ci.AssetId),
                        TypeColor = isFolder ? null : GetTypeBrush(ci.TypeId),
                        TypeName = isFolder ? null : ResolveTypeName(ci.TypeId),
                    };
                    if (PassesTypeFilter(item))
                    {
                        list.Add(item);
                    }
                }
                list.Sort(AssetDisplayComparer.Instance); // 通常表示と同じ並び(背景スレッドで整列)。
                return list;
            }); // token は渡さない(渡すとキャンセル時に await が TaskCanceledException を投げる)。内部の IsCancellationRequested で打ち切る。

            // 戻りは UI スレッド(ConfigureAwait なし)。全件を1回の Reset で反映 → グリッドは可視分だけ実体化。
            if (token.IsCancellationRequested || results is null)
            {
                return;
            }
            FilteredAssetItems.ReplaceAll(results);
            StatusText = GetAssetCountText();
        }

        // ===== 新規作成("New > 型") =====

        /// <summary>現在フォルダにこの型の空アセットを新規作成して選択する(右クリック「New Asset」)。</summary>
        /// <summary>
        /// 新規アセットを現在フォルダに作る。factory が作成オプションを持つなら、先に factory 自身の対話
        /// (<see cref="IAssetFactory.ConfigureAsync"/>。例: 行構造体ピッカー)を通す。キャンセル = 作らない。
        /// </summary>
        public async Task<string?> CreateAssetAsync(AssetTypeDescriptor descriptor)
        {
            if (descriptor.Factory is null || _sources.IsVirtual(_currentFolder))
            {
                StatusText = "Cannot create an asset here.";
                return null;
            }
            string folder = _currentFolder;
            object? options = descriptor.Factory.CreateDefaultOptions();
            if (!await descriptor.Factory.ConfigureAsync(options, folder)) { return null; }

            string? newVirtual = _assetTools.CreateAsset((SubclassOf<Asset>)descriptor.Type, folder, baseName: null, options, configure: null);
            if (newVirtual is null)
            {
                StatusText = $"Failed to create {descriptor.DisplayName}.";
                return null;
            }
            // 作成直後は名前をすぐ変更できるようインライン編集状態にする(New Folder と同じ振る舞い)。
            SelectAfterRefresh(newVirtual, beginRename: true);
            StatusText = $"Created {descriptor.DisplayName}";
            return newVirtual;
        }

        /// <summary>選択中のアセットを複製する(右クリック「Duplicate」)。</summary>
        public int DuplicateSelected()
        {
            int duplicated = 0;
            string? last = null;
            foreach (AssetViewItem item in SelectedItems.ToList())
            {
                if (item.IsFolder || item.IsPendingCreate)
                {
                    continue; // 当面はアセットのみ
                }
                if (_assetTools.DuplicateAsset(item.VirtualPath) is { } newVirtual)
                {
                    duplicated++;
                    last = newVirtual;
                }
            }
            if (last != null)
            {
                SelectAfterRefresh(last);
            }
            StatusText = $"Duplicated {duplicated}";
            return duplicated;
        }

        public bool CanDuplicateSelected => SelectedItems.Any(i => i is { IsFolder: false, IsPendingCreate: false });

        // 一覧を取り直して、指定の仮想パスのアイテムを単一選択する。
        // beginRename=true で選択後にインライン リネームを開始する(新規作成直後の名前入力用)。
        private void SelectAfterRefresh(string virtualPath, bool beginRename = false)
        {
            RefreshSourceItems(_currentFolder);
            if (_sourceItems.FirstOrDefault(i => i.VirtualPath == virtualPath) is { } item)
            {
                SelectedItems.Clear();
                SelectedItems.Add(item);
                if (beginRename)
                {
                    BeginRename(item);
                }
            }
        }

        // ===== ドラッグ&ドロップ インポート =====

        /// <summary>現在表示中のフォルダ(仮想パス)。空き領域メニュー(Show in Explorer 等)が参照する。</summary>
        public string CurrentFolder => _currentFolder;

        // アプリ内ドロップ(アウトライナーのエンティティ → Prefab 化など)の受け口。
        // ContentBrowser は中身を知らない —— ペイロードの解釈は所有モジュールが差す(依存は下向きのみ)。
        private readonly IContentDropHandler[] _dropHandlers;

        /// <summary>アプリ内ペイロードを受け取れるか(ドラッグ中の可否表示に使う)。</summary>
        public bool CanAcceptDrop(Avalonia.Input.IDataObject data) =>
            _dropHandlers.Any(h => h.CanAccept(data));

        /// <summary>アプリ内ペイロードのドロップを処理する(最初に受け取れると答えたハンドラが担当)。</summary>
        public async System.Threading.Tasks.Task<bool> DropAsync(Avalonia.Input.IDataObject data)
        {
            foreach (IContentDropHandler handler in _dropHandlers)
            {
                try
                {
                    if (handler.CanAccept(data) && await handler.DropAsync(data, _currentFolder))
                    {
                        return true;
                    }
                }
                catch (System.Exception e)
                {
                    // ドロップは view 層が例外を Debug 出力にしか流さない=リリース起動では完全に不可視。
                    // 「ドロップしたのに何も起きない」の原因が読めるよう、ここで Output Log へ出す。
                    _log.Log(LogLevel.Error,
                        $"ドロップ処理で例外({handler.GetType().Name}): {e}", category: "ContentBrowser");
                }
            }
            return false;
        }

        public bool CanImportFiles(IReadOnlyList<string> paths)
        {
            if (paths.Count == 0 ||
                _sources.IsVirtual(_currentFolder) ||
                !_mount.TryResolve(_currentFolder, out string real) ||
                string.IsNullOrEmpty(real))
            {
                return false;
            }
            return paths.Any(p => _assetImporterRegistry.FindImporter(p) is not null);
        }

        public int ImportFiles(IReadOnlyList<string> paths)
        {
            int imported = 0, skipped = 0;
            foreach (string path in paths)
            {
                // import → .znasset 生成 → 現在フォルダへ配置・登録はサービスの責務。
                if (_importService.ImportInto(_currentFolder, path) is not null)
                {
                    imported++;
                }
                else
                {
                    skipped++;
                }
            }
            if (imported > 0)
            {
                RefreshSourceItems(_currentFolder);
            }
            StatusText = skipped > 0 ? $"Imported {imported}, skipped {skipped}" : $"Imported {imported}";
            return imported;
        }

        // D&D インポートは時間がかかる(外部ツール=Fbx2Asset 起動・大きいメッシュ変換)。UI スレッドを
        // 塞がないようバックグラウンドで実行し、結果反映(StatusText/一覧更新)だけ UI スレッドへ戻す。
        // 同時実行を1件に制限する。重い import 中の再ドロップが同名 .znasset へ同時書き込みして
        // 「being used by another process」になるのを防ぐ(完了まで以降のドロップは無視)。
        private bool _isImporting;
        private readonly IImportOptionsPrompt _importPrompt;

        public async System.Threading.Tasks.Task ImportFilesAsync(IReadOnlyList<string> paths)
        {
            if (paths.Count == 0)
            {
                return;
            }
            if (_isImporting)
            {
                StatusText = "Import already in progress…";
                return;
            }
            _isImporting = true;
            string folder = _currentFolder;
            StatusText = paths.Count == 1 ? "Importing 1 file..." : $"Importing {paths.Count} files...";
            try
            {
                // UI スレッド上で await(native 変換/外部プロセス待ちだけ非同期)。Task.Run で別スレッドに逃がすと
                // ImportInto→TryWriteAsset(ContentDatabase 更新=UI スレッド前提)が「Call from invalid thread」になる。
                // 段取り: 1) 設定ダイアログはファイル順に逐次(ユーザー操作)、2) 変換は複数ファイルを並列に走らせる
                // (native 側は再入可能。採用=ContentDatabase 更新は await 継続として UI スレッドで直列化される)。
                int imported = 0, skipped = 0;
                bool cancelled = false;
                var queued = new List<(string Path, object? Options)>(paths.Count);
                // 「Import All」: 以降の同型 options へ同じ設定を複製する(型が違う=別インポータには尋ね直す)。
                object? applyToAll = null;
                for (int i = 0; i < paths.Count; ++i)
                {
                    string path = paths[i];
                    // 設定は「前回の記録 → 既定」。設定を持たないインポータ(null)はダイアログなしで進む。
                    object? options = _importService.CreateOptions(path);
                    if (options != null)
                    {
                        if (applyToAll != null && applyToAll.GetType() == options.GetType())
                        {
                            options = ImportOptionsJson.Clone(applyToAll);
                        }
                        else
                        {
                            ImportPromptChoice choice = await _importPrompt.PromptAsync(new ImportPromptRequest
                            {
                                SourcePath = path,
                                TargetFolderVirtual = folder,
                                Options = options,
                                RemainingCount = paths.Count - i - 1,
                            });
                            if (choice == ImportPromptChoice.Cancel)
                            {
                                cancelled = true;
                                break; // 残りも取りやめ
                            }
                            if (choice == ImportPromptChoice.ImportAll)
                            {
                                applyToAll = options;
                            }
                        }
                    }
                    queued.Add((path, options));
                }

                // 並列度 = 論理コア数(FBX 変換は CPU バウンド)。同じ対象フォルダへの採用は UI スレッド上で直列化される。
                using var throttle = new System.Threading.SemaphoreSlim(Math.Max(1, Environment.ProcessorCount));
                var tasks = new List<System.Threading.Tasks.Task<string?>>(queued.Count);
                foreach ((string path, object? options) in queued)
                {
                    tasks.Add(ImportOneThrottledAsync(throttle, folder, path, options));
                }
                foreach (string? created in await System.Threading.Tasks.Task.WhenAll(tasks))
                {
                    if (created is not null) { imported++; } else { skipped++; }
                }

                if (imported > 0)
                {
                    RefreshSourceItems(folder);
                }
                StatusText = cancelled
                    ? $"Import cancelled ({imported} imported)"
                    : skipped > 0 ? $"Imported {imported}, skipped {skipped}" : $"Imported {imported}";
            }
            finally
            {
                _isImporting = false;
            }
        }

        // 1 ファイルのインポート(同時実行数をセマフォで抑える)。UI スレッドで開始し、待機は非同期。
        private async System.Threading.Tasks.Task<string?> ImportOneThrottledAsync(
            System.Threading.SemaphoreSlim throttle, string folder, string path, object? options)
        {
            await throttle.WaitAsync();
            try
            {
                return await _importService.ImportIntoAsync(folder, path, options);
            }
            finally
            {
                throttle.Release();
            }
        }

        // ===== 削除 / 再インポート =====

        /// <summary>削除可能な選択(未確定の仮アイテム以外)があるか。</summary>
        public bool CanDeleteSelected => SelectedItems.Any(i => !i.IsPendingCreate);

        public int DeleteSelected()
        {
            int deleted = 0;
            foreach (AssetViewItem item in SelectedItems.ToList())
            {
                if (item.IsPendingCreate)
                {
                    continue; // 未確定の仮アイテムはディスクに無い
                }
                bool ok = item.IsFolder
                    ? _assetTools.DeleteFolder(item.VirtualPath) // フォルダは中身ごと
                    : _assetTools.DeleteAsset(item.VirtualPath);
                if (ok)
                {
                    deleted++;
                }
            }
            if (deleted > 0)
            {
                RefreshSourceItems(_currentFolder);
            }
            StatusText = $"Deleted {deleted}";
            return deleted;
        }

        public async Task<int> ReimportSelectedAsync()
        {
            int reimported = 0, failed = 0;
            foreach (AssetViewItem item in SelectedItems.ToList())
            {
                if (item.IsFolder || item.IsPendingCreate)
                {
                    continue;
                }
                if (await TryReimportAsync(item))
                {
                    reimported++;
                }
                else
                {
                    failed++;
                }
            }
            if (reimported > 0)
            {
                RefreshSourceItems(_currentFolder);
            }
            StatusText = failed > 0 ? $"Reimported {reimported}, failed {failed}" : $"Reimported {reimported}";
            return reimported;
        }

        // 再インポート(ソース再読込 + 同一 AssetId で焼き直し)はサービスに委譲。シーン由来(FBX 等)は
        // ソースの取り込み先フォルダごと焼き直される(兄弟アセットも更新)。
        private async Task<bool> TryReimportAsync(AssetViewItem item)
        {
            if (!await _importService.ReimportAssetAsync(item.VirtualPath))
            {
                return false;
            }
            _thumbnails.Invalidate(item.AssetId); // 内容が変わったので次回再デコード
            return true;
        }

        public IReadOnlyList<object> GetSelectedItems() => SelectedItems.Cast<object>().ToList();

        private string GetAssetCountText()
        {
            string itemWord = FilteredAssetItems.Count == 1 ? "item" : "items";
            return $"{FilteredAssetItems.Count} {itemWord} ({SelectedItems.Count} selected)";
        }

        // dirty 変化を該当アイテムの表示キャッシュへ反映する(同一インスタンスを FilteredAssetItems と共有)。
        // フォルダは再構築しない(スクロール/選択保持)。保存で dirty→false になったら中身が変わったので、
        // そのアセットのサムネだけターゲット無効化して再取得する(旧 OverwriteAsync→OnFileLoaded→全再構築の代替)。
        // サムネ無効化通知 → 該当タイルの再デコード(生成完了の反映。任意スレッドから届く)。
        private void OnThumbnailInvalidated(AssetId id) => Dispatcher.UIThread.Post(() =>
        {
            foreach (AssetViewItem item in _sourceItems)
            {
                if (item.AssetId == id)
                {
                    LoadThumbnail(item);
                }
            }
        });

        private void OnAssetDirtyChanged(AssetDirtyChanged e) => Dispatcher.UIThread.Post(() =>
        {
            foreach (AssetViewItem item in _sourceItems)
            {
                if (item.AssetId != e.Id)
                {
                    continue;
                }
                item.IsDirty = e.IsDirty;
                if (!e.IsDirty)
                {
                    _thumbnails.Invalidate(item.AssetId); // 保存済み=ディスク内容が変わったので次回再デコード
                    LoadThumbnail(item);                   // 可視なら即再取得(不可視でも無害)
                }
            }
        });

        public void Dispose()
        {
            _sources.Changed -= OnSourcesChanged;
            _assetManager.DirtyChanged -= OnAssetDirtyChanged;
            _thumbnails.Invalidated -= OnThumbnailInvalidated;
            _searchCts?.Cancel();
            _searchCts?.Dispose();
            _searchCts = null;
        }
    }
}
