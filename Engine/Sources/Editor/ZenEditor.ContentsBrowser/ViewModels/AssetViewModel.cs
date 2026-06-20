using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.ContentsBrowser.Models;
using ZenEditor.ContentsBrowser.Services;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    public delegate void CreateFolderHandler();

    public sealed partial class AssetViewModel : ObservableObject, IDisposable, IMenuContextProvider
    {
        /// <summary>現在のフォルダで表示中のアイテム（検索フィルタ適用後）。</summary>
        public ObservableCollection<AssetViewItem> FilteredAssetItems { get; } = new();

        /// <summary>現在のフォルダ直下の全アイテム（検索していないときに表示）。</summary>
        private readonly List<AssetViewItem> _sourceItems = new();

        private string _filterText = string.Empty;
        private string _currentFolder = "/";
        private CancellationTokenSource? _searchCts;

        private const int SearchDebounceMs = 250;
        private const int SearchBatchSize = 64;

        /// <summary>選択中のアイテム。</summary>
        public ObservableCollection<AssetViewItem> SelectedItems { get; } = new();

        private readonly IAssetTypeRegistry _assetTypeRegistry;
        private readonly IAssetDatabase _assetDatabase;
        private readonly IAssetImportService _importService;
        private readonly ContentBrowserDataService _contentBrowserDataService;
        private readonly IAssetEditorService _assetEditorService;

        internal event CreateFolderHandler CreateFolderHandler = delegate { };

        /// <summary>フォルダがダブルクリックで開かれたとき（その仮想パス）。ツリー同期に使う。</summary>
        public event Action<string> FolderNavigated = delegate { };

        /// <summary>フォルダ構成（作成・リネーム）が変わったとき。左ツリーの再構築に使う。</summary>
        internal event Action FolderStructureChanged = delegate { };

        [ObservableProperty]
        private string _statusText = string.Empty;

        public AssetViewModel(
            IAssetTypeRegistry assetTypeRegistry,
            IAssetDatabase assetDatabase,
            IAssetImportService importService,
            ContentBrowserDataService contentBrowserDataService,
            IAssetEditorService assetEditorService)
        {
            _assetTypeRegistry = assetTypeRegistry;
            _assetDatabase = assetDatabase;
            _importService = importService;
            _contentBrowserDataService = contentBrowserDataService;
            _assetEditorService = assetEditorService;

            _contentBrowserDataService.ItemDataUpdated += HandleItemDataUpdated;
            // 選択が変わったらステータスの選択数を更新する。
            SelectedItems.CollectionChanged += (_, _) => StatusText = GetAssetCountText();
            _statusText = GetAssetCountText();
        }

        /// <summary>
        /// アイテムがダブルクリック等で「実行」されたときの処理。
        /// フォルダなら下の階層へ移動、アセットなら型に応じた編集ウィンドウを開く。
        /// </summary>
        public void ActivateItem(AssetViewItem item)
        {
            if (item.IsFolder)
            {
                // 実際のグリッド更新は ContentBrowserViewModel.NavigateTo が行う（履歴管理のため）。
                FolderNavigated.Invoke(item.VirtualPath);
                return;
            }

            AssetPathHelper.TryGetAssetPathToFilePath(item.VirtualPath, out string realPath);
            _assetEditorService.OpenAsset(new AssetEditorRequest
            {
                VirtualPath = item.VirtualPath,
                RealPath = string.IsNullOrEmpty(realPath) ? null : realPath,
                Extension = Path.GetExtension(item.VirtualPath).ToLowerInvariant(),
            });
        }

        [RelayCommand]
        private void CreateFolder()
        {
            CreateFolderHandler.Invoke();
        }

        /// <summary>
        /// 現在フォルダ配下に新しいフォルダを作る。名前はユニーク化した既定名（"New Folder"）で実作成し、
        /// 直後にインライン編集状態にして選択する。
        /// </summary>
        public void BeginCreateFolder()
        {
            string parent = _currentFolder;
            string name = GenerateUniqueFolderName(parent, "New Folder", excludeName: null);

            if (!_contentBrowserDataService.CreateFolder(parent, name, out string newPath))
            {
                // 仮想ルート直下などコンテンツルートに乗らない場所では作成できない。
                StatusText = "Cannot create a folder here.";
                return;
            }

            RefreshSourceItems(parent);

            AssetViewItem? created = _sourceItems.FirstOrDefault(i => i.VirtualPath == newPath);
            if (created != null)
            {
                SelectedItems.Clear();
                SelectedItems.Add(created);
                BeginRename(created);
            }

            FolderStructureChanged.Invoke();
        }

        /// <summary>指定アイテムのインライン編集を開始する（検証関数を仕込んでから）。</summary>
        public void BeginRename(AssetViewItem item)
        {
            string parent = GetParentPath(item.VirtualPath);
            string currentName = AssetPathHelper.GetShortName(item.VirtualPath);
            item.Validator = text => IsValidNameInput(parent, currentName, text);
            item.BeginRename();
        }

        /// <summary>
        /// インライン編集が確定したとき（Enter / フォーカスアウト）に View から呼ばれる。
        /// フォルダなら実フォルダ名へ反映し、左ツリーも更新する。使用不可文字・重複は自動補正し、
        /// 表示名(仮想)も必ず実体と一致させる。非フォルダ（アセット）は表示のみ補正する。
        /// </summary>
        public void OnRenameCommitted(AssetViewItem item)
        {
            if (!item.IsEditing)
            {
                return; // 既に確定済み（二重発火を無視）。
            }

            string typed = item.EditingName;

            if (item.IsFolder)
            {
                string oldPath = item.VirtualPath;
                string parent = GetParentPath(oldPath);
                string currentName = AssetPathHelper.GetShortName(oldPath);

                string desired = SanitizeFolderName(typed);
                if (string.IsNullOrEmpty(desired))
                {
                    desired = currentName; // 空なら現在名のまま。
                }
                string finalName = GenerateUniqueFolderName(parent, desired, excludeName: currentName);

                if (finalName != currentName &&
                    _contentBrowserDataService.RenameFolder(oldPath, finalName, out string newPath))
                {
                    item.EndEditing();
                    RefreshSourceItems(_currentFolder);
                    AssetViewItem? renamed = _sourceItems.FirstOrDefault(i => i.VirtualPath == newPath);
                    if (renamed != null)
                    {
                        SelectedItems.Clear();
                        SelectedItems.Add(renamed);
                    }
                    // 左ツリー（フォルダ階層）も更新する。
                    FolderStructureChanged.Invoke();
                }
                else
                {
                    // 変更なし or リネーム失敗 → 現在名のまま（表示も実体と一致させる）。
                    item.ApplyName(currentName);
                }
                return;
            }

            // 非フォルダ（アセット）の一般リネーム（実体は未変更・表示のみ補正）。
            string clean = SanitizeFolderName(typed);
            item.ApplyName(string.IsNullOrEmpty(clean) ? item.DisplayName : clean);
        }

        /// <summary>編集がキャンセルされたとき。新規作成フォルダは既定名のまま残す。</summary>
        public void OnRenameCancelled(AssetViewItem item)
        {
            item.EndEditing();
        }

        /// <summary>編集中テキストが有効か（使用不可文字を含まず・空でなく・同名フォルダが無い）。</summary>
        private bool IsValidNameInput(string parent, string currentName, string text)
        {
            if (string.IsNullOrWhiteSpace(text))
            {
                return false;
            }

            char[] invalid = Path.GetInvalidFileNameChars();
            foreach (char c in text)
            {
                if (Array.IndexOf(invalid, c) >= 0)
                {
                    return false;
                }
            }

            string trimmed = text.Trim();
            if (trimmed.Length == 0 || trimmed.EndsWith(".", StringComparison.Ordinal))
            {
                return false;
            }

            // 自分以外に同名フォルダがあれば無効。
            if (!string.Equals(trimmed, currentName, StringComparison.OrdinalIgnoreCase))
            {
                foreach (ContentBrowserItemData data in _contentBrowserDataService.EnumerateItemsUnderPath(parent))
                {
                    if (data.IsFolder() &&
                        string.Equals(data.GetItemName(), trimmed, StringComparison.OrdinalIgnoreCase))
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        /// <summary>parent 配下で baseName と重複しないフォルダ名を返す（"New Folder" → "New Folder 2" …）。</summary>
        private string GenerateUniqueFolderName(string parent, string baseName, string? excludeName)
        {
            var existing = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (ContentBrowserItemData data in _contentBrowserDataService.EnumerateItemsUnderPath(parent))
            {
                if (data.IsFolder())
                {
                    existing.Add(data.GetItemName());
                }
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
                string candidate = $"{baseName} {i}";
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

        private static string SanitizeFolderName(string name)
        {
            char[] invalid = Path.GetInvalidFileNameChars();
            var sb = new System.Text.StringBuilder(name.Length);
            foreach (char c in name)
            {
                if (Array.IndexOf(invalid, c) < 0)
                {
                    sb.Append(c);
                }
            }
            // Windows は末尾のドット・空白を嫌うため落とす。
            return sb.ToString().Trim().TrimEnd('.').Trim();
        }

        public void RefreshSourceItems(string folderPath)
        {
            _currentFolder = folderPath;
            _sourceItems.Clear();
            SelectedItems.Clear();

            foreach (ContentBrowserItemData item in _contentBrowserDataService.EnumerateItemsUnderPath(folderPath))
            {
                _sourceItems.Add(new AssetViewItem(item));
            }

            UpdateView();
        }

        /// <summary>検索フィルタ文字列を設定し、表示を更新する。</summary>
        public void SetFilter(string? text)
        {
            _filterText = text ?? string.Empty;
            UpdateView();
        }

        /// <summary>
        /// 検索が空なら現在フォルダ直下を表示。検索があれば、選択フォルダ「以下全階層」を
        /// 再帰的にインクリメンタル検索する（デバウンス＋バックグラウンド＋キャンセル）。
        /// </summary>
        private void UpdateView()
        {
            // 進行中の検索があればキャンセル。
            _searchCts?.Cancel();
            _searchCts?.Dispose();
            _searchCts = null;

            if (string.IsNullOrWhiteSpace(_filterText))
            {
                // 直下のみ表示。
                FilteredAssetItems.Clear();
                foreach (AssetViewItem item in _sourceItems)
                {
                    FilteredAssetItems.Add(item);
                }
                StatusText = GetAssetCountText();
                return;
            }

            var cts = new CancellationTokenSource();
            _searchCts = cts;
            _ = RunRecursiveSearchAsync(_currentFolder, _filterText, cts.Token);
        }

        private async Task RunRecursiveSearchAsync(string rootFolder, string query, CancellationToken token)
        {
            // デバウンス: 連続入力中は前回をキャンセルし、入力が落ち着いてから走らせる。
            try
            {
                await Task.Delay(SearchDebounceMs, token);
            }
            catch (OperationCanceledException)
            {
                return;
            }

            FilteredAssetItems.Clear();
            StatusText = "Searching…";

            // 配下全階層をバックグラウンドで走査し、一致をバッチで UI に流す。
            await Task.Run(() =>
            {
                var batch = new List<AssetViewItem>(SearchBatchSize);

                void Flush()
                {
                    if (batch.Count == 0)
                    {
                        return;
                    }
                    var toAdd = batch.ToArray();
                    batch.Clear();
                    Dispatcher.UIThread.Post(() =>
                    {
                        if (token.IsCancellationRequested)
                        {
                            return;
                        }
                        foreach (AssetViewItem item in toAdd)
                        {
                            FilteredAssetItems.Add(item);
                        }
                        StatusText = GetAssetCountText();
                    });
                }

                foreach (ContentBrowserItemData data in _contentBrowserDataService.EnumerateAllItemsUnderPath(rootFolder))
                {
                    if (token.IsCancellationRequested)
                    {
                        return;
                    }
                    if (data.GetItemName().Contains(query, StringComparison.OrdinalIgnoreCase))
                    {
                        batch.Add(new AssetViewItem(data));
                        if (batch.Count >= SearchBatchSize)
                        {
                            Flush();
                        }
                    }
                }

                Flush();
            }, token);

            if (!token.IsCancellationRequested)
            {
                Dispatcher.UIThread.Post(() => StatusText = GetAssetCountText());
            }
        }

        // ===== エクスプローラからのドラッグ&ドロップ インポート =====

        /// <summary>
        /// これらのファイルをこの場所へインポートできるか。
        /// 現在フォルダが実フォルダに対応し、かつ 1 つ以上に対応インポータがあれば可。
        /// プラグインが登録したインポータも同じレジストリ経由でここに効く。
        /// </summary>
        public bool CanImportFiles(IReadOnlyList<string> paths)
        {
            if (paths.Count == 0 ||
                !AssetPathHelper.TryGetAssetPathToFilePath(_currentFolder, out string real) ||
                string.IsNullOrEmpty(real))
            {
                return false;
            }
            foreach (string path in paths)
            {
                if (_assetTypeRegistry.TryResolveImporter(path, out _))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>対応インポータを持つファイルを現在フォルダへ取り込む。取り込んだ件数を返す。</summary>
        public int ImportFiles(IReadOnlyList<string> paths)
        {
            int imported = 0;
            int skipped = 0;
            foreach (string path in paths)
            {
                if (!_assetTypeRegistry.TryResolveImporter(path, out _))
                {
                    skipped++;
                    continue;
                }
                // 検証 + リインポート記録の生成(将来の永続化で使う)。可視成果はフォルダへの取り込み。
                _importService.Import(path);
                if (_assetDatabase.TryAddExternalFile(_currentFolder, path, out _))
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

        /// <summary>右クリックメニュー構築時に選択中アイテムを供給する。</summary>
        public IReadOnlyList<object> GetSelectedItems() => SelectedItems.Cast<object>().ToList();

        public void HandleItemDataUpdated()
        {
            StatusText = GetAssetCountText();
        }

        private string GetAssetCountText()
        {
            string itemWord = FilteredAssetItems.Count == 1 ? "item" : "items";
            return $"{FilteredAssetItems.Count} {itemWord} ({SelectedItems.Count} selected)";
        }

        public void Dispose()
        {
            _searchCts?.Cancel();
            _searchCts?.Dispose();
            _searchCts = null;
            _contentBrowserDataService.ItemDataUpdated -= HandleItemDataUpdated;
        }
    }
}
