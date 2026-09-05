using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using ZenEditor.ContentBrowser.Services;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.ContentBrowser.ViewModels
{
    public partial class ContentBrowserViewModel : ObservableObject, IDisposable, IContentBrowserPane
    {
        private const string RootPath = "/";

        private readonly NavigationHistory _history = new(RootPath);
        private readonly ContentSourceRegistry _sources;
        private readonly IClipboardService? _clipboard;
        private readonly ContentBrowserPaneRegistry? _registry;
        private bool _disposed;

        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        /// <summary>現在表示中のフォルダ仮想パス。</summary>
        [ObservableProperty]
        public partial string CurrentPath { get; set; } = RootPath;

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(GoBackCommand))]
        public partial bool CanGoBack { get; set; }

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(GoForwardCommand))]
        public partial bool CanGoForward { get; set; }

        /// <summary>パンくず(全セグメント)。幅が足りない分は BreadcrumbPanel が畳み、<see cref="CollapsedBreadcrumbs"/> に映す。</summary>
        public ObservableCollection<BreadcrumbSegment> Breadcrumbs { get; } = new();

        /// <summary>« にまとめられたセグメント(ルート側から)。</summary>
        public ObservableCollection<BreadcrumbSegment> CollapsedBreadcrumbs { get; } = new();

        /// <summary>アドレスバーがテキスト編集モードか。</summary>
        [ObservableProperty]
        public partial bool IsEditingPath { get; set; }

        [ObservableProperty]
        public partial string EditPathText { get; set; } = string.Empty;

        /// <summary>編集確定に失敗した理由(非 null で赤枠 + ツールチップ)。</summary>
        [ObservableProperty]
        public partial string? EditPathError { get; set; }

        /// <summary>表示中フォルダ(<see cref="IContentBrowserPane"/>。台帳経由の利用者向け)。</summary>
        public string CurrentFolder => AssetViewModel.CurrentFolder;

        public DirectoryTreeViewModel DirectoryTree { get; }
        public AssetViewModel AssetViewModel { get; }

        public ContentBrowserViewModel(
            DirectoryTreeViewModel directoryTreeViewModel,
            AssetViewModel assetViewModel,
            ContentSourceRegistry sources,
            IClipboardService? clipboard = null,
            ContentBrowserPaneRegistry? registry = null)
        {
            _sources = sources;
            _clipboard = clipboard;
            _registry = registry;
            DirectoryTree = directoryTreeViewModel;
            AssetViewModel = assetViewModel;
            // 子 VM から所有ペインへ辿れるようにする(コマンドは ctx.Source=子 VM から親を引く)。
            DirectoryTree.Owner = this;
            AssetViewModel.Owner = this;
            _registry?.Register(this);

            DirectoryTree.SelectedPathChanged += OnTreeFolderSelected;
            AssetViewModel.CreateFolderHandler += AssetViewModel_CreateNewFolder;
            AssetViewModel.FolderNavigated += OnAssetFolderActivated;
            AssetViewModel.FolderStructureChanged += OnFolderStructureChanged;

            UpdateBreadcrumbs(RootPath);
        }

        // ===== ナビゲーション =====

        /// <summary>ユーザー操作(ツリー選択/ダブルクリック/パンくず)による移動。履歴を積む。</summary>
        public void NavigateTo(string path)
        {
            if (string.IsNullOrEmpty(path))
            {
                return;
            }
            if (path == CurrentPath)
            {
                SetCurrent(path);
                return;
            }
            _history.NavigateTo(path);
            SetCurrent(_history.Current);
        }

        /// <summary>
        /// 詳細パネル等からの「このアセットを表示せよ」。アセットの親フォルダへ移動(階層/ツリー/パンくずも同期)し、
        /// グリッドで選択して可視域へスクロールする。<see cref="IContentBrowserNavigator"/>。
        /// </summary>
        public void RevealAsset(string assetVirtualPath)
        {
            if (string.IsNullOrEmpty(assetVirtualPath))
            {
                return;
            }
            // 検索中はフィルタで対象が隠れ、遷移したか分かりにくい。遷移前に検索を解除してから移動する
            // (空→空は変更なしで no-op なので、実質「検索中のみ」クリアされる。CreateNewFolder と同じ作法)。
            SearchText = string.Empty;
            int slash = assetVirtualPath.LastIndexOf('/');
            string folder = slash <= 0 ? RootPath : assetVirtualPath.Substring(0, slash);
            NavigateTo(folder);                       // 階層移動(ツリー/パンくず/グリッド更新)
            AssetViewModel.RevealItem(assetVirtualPath); // グリッドで選択 + ScrollIntoView 要求
        }

        [RelayCommand(CanExecute = nameof(CanGoBack))]
        private void GoBack()
        {
            if (_history.Back())
            {
                SetCurrent(_history.Current);
            }
        }

        [RelayCommand(CanExecute = nameof(CanGoForward))]
        private void GoForward()
        {
            if (_history.Forward())
            {
                SetCurrent(_history.Current);
            }
        }

        /// <summary>親フォルダへ(Backspace / Alt+Up)。ルートでは何もしない。</summary>
        public void NavigateUp()
        {
            if (CurrentPath == RootPath)
            {
                return;
            }
            int slash = CurrentPath.LastIndexOf('/');
            NavigateTo(slash <= 0 ? RootPath : CurrentPath.Substring(0, slash));
        }

        [RelayCommand]
        private void NavigateToPath(string? path)
        {
            if (!string.IsNullOrEmpty(path))
            {
                NavigateTo(path);
            }
        }

        /// <summary>履歴に依らず、指定パスを実際に表示する(グリッド更新+ツリー同期+パンくず)。</summary>
        private void SetCurrent(string path)
        {
            CurrentPath = path;
            AssetViewModel.RefreshSourceItems(path);
            DirectoryTree.SelectPath(path); // silent: SelectedPathChanged を発火させない
            UpdateBreadcrumbs(path);
            CanGoBack = _history.CanBack;
            CanGoForward = _history.CanForward;
        }

        private void UpdateBreadcrumbs(string path)
        {
            IsEditingPath = false;
            Breadcrumbs.Clear();
            CollapsedBreadcrumbs.Clear();

            string[] parts = string.IsNullOrEmpty(path) || path == RootPath
                ? Array.Empty<string>()
                : path.Split('/', StringSplitOptions.RemoveEmptyEntries);

            Breadcrumbs.Add(new BreadcrumbSegment("Content", RootPath,
                isCurrent: parts.Length == 0, hasChildren: _sources.Roots.Count > 0));

            string current = string.Empty;
            for (int i = 0; i < parts.Length; i++)
            {
                current += "/" + parts[i];
                Breadcrumbs.Add(new BreadcrumbSegment(parts[i], current,
                    isCurrent: i == parts.Length - 1, hasChildren: _sources.HasChildren(current)));
            }
        }

        // ===== アドレスバー =====

        /// <summary>セグメント直下のフォルダ一覧(› ドロップダウン用。開いた時点で取得)。現在経路上のものは IsOnCurrentPath。</summary>
        public IReadOnlyList<BreadcrumbSegment> GetChildFolders(BreadcrumbSegment segment)
        {
            return ChildFoldersOf(segment.Path)
                .Select(c => new BreadcrumbSegment(c.DisplayName, c.Path,
                    isOnCurrentPath: CurrentPath == c.Path || CurrentPath.StartsWith(c.Path + "/", StringComparison.Ordinal)))
                .ToList();
        }

        /// <summary>BreadcrumbPanel が畳んだ数を受け取り、« の一覧を更新する。</summary>
        public void SetCollapsedBreadcrumbCount(int hiddenCount)
        {
            hiddenCount = Math.Clamp(hiddenCount, 0, Breadcrumbs.Count);
            if (CollapsedBreadcrumbs.Count == hiddenCount
                && CollapsedBreadcrumbs.Zip(Breadcrumbs).All(p => p.First == p.Second))
            {
                return;
            }
            CollapsedBreadcrumbs.Clear();
            for (int i = 0; i < hiddenCount; i++)
            {
                CollapsedBreadcrumbs.Add(Breadcrumbs[i]);
            }
        }

        [RelayCommand]
        private void BeginEditPath()
        {
            EditPathText = CurrentPath;
            EditPathError = null;
            IsEditingPath = true;
        }

        [RelayCommand]
        private void CancelEditPath()
        {
            IsEditingPath = false;
            EditPathError = null;
        }

        /// <summary>入力パスを正規化→解決して移動。見つからなければ編集モードのままエラー表示。</summary>
        [RelayCommand]
        private void CommitEditPath()
        {
            string normalized = AddressPath.Normalize(EditPathText);
            AddressResolution? resolved = AddressPath.Resolve(normalized, ChildFoldersOf, _sources.GetItems);
            if (resolved == null)
            {
                EditPathError = "Folder not found: " + normalized;
                return;
            }
            EditPathError = null;
            IsEditingPath = false;
            if (resolved.AssetPath != null)
            {
                RevealAsset(resolved.AssetPath);
            }
            else
            {
                NavigateTo(resolved.FolderPath);
            }
        }

        [RelayCommand]
        private async System.Threading.Tasks.Task CopyCurrentPath()
        {
            if (_clipboard != null)
            {
                await _clipboard.SetTextAsync(CurrentPath);
            }
        }

        private IReadOnlyList<ContentItem> ChildFoldersOf(string path) =>
            path == RootPath ? _sources.Roots : _sources.GetFolders(path);

        // ===== イベント受け取り =====

        /// <summary>ツリーでフォルダ選択した。</summary>
        private void OnTreeFolderSelected(string folderPath) => NavigateTo(folderPath);

        /// <summary>アセットビューでフォルダをダブルクリックした。</summary>
        private void OnAssetFolderActivated(string folderPath) => NavigateTo(folderPath);

        // ===== その他 =====

        /// <summary>現在フォルダ配下に新規フォルダを作成し、インライン編集状態にする。</summary>
        public void CreateNewFolder()
        {
            // フィルタ中だと新規フォルダが一覧に出ないので解除してから作成する。
            SearchText = string.Empty;
            AssetViewModel.BeginCreateFolder();
        }

        private void AssetViewModel_CreateNewFolder() => CreateNewFolder();

        /// <summary>フォルダ作成・リネームで構成が変わったとき。ツリーは source 変更で自動追従済みなので位置を選び直すだけ。</summary>
        private void OnFolderStructureChanged()
        {
            DirectoryTree.SelectPath(CurrentPath);
        }

        partial void OnSearchTextChanged(string value)
        {
            AssetViewModel.SetFilter(value);
        }

        /// <summary>View がフォーカスを得たとき。外部からの reveal 先(アクティブペイン)を更新する。</summary>
        internal void NotifyFocused() => _registry?.NotifyFocused(this);

        public void Dispose()
        {
            if (_disposed)
            {
                return;
            }
            _disposed = true;
            _registry?.Unregister(this);
            DirectoryTree.SelectedPathChanged -= OnTreeFolderSelected;
            AssetViewModel.CreateFolderHandler -= AssetViewModel_CreateNewFolder;
            AssetViewModel.FolderNavigated -= OnAssetFolderActivated;
            AssetViewModel.FolderStructureChanged -= OnFolderStructureChanged;
            AssetViewModel.Dispose();
            DirectoryTree.Dispose();
        }
    }
}
