using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using ZenEditor.ContentsBrowser.Services;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    public partial class ContentBrowserViewModel : ObservableObject, IDisposable
    {
        private const string RootPath = "/";

        private readonly ContentBrowserDataService _contentBrowserDataService;

        private readonly NavigationHistory _history = new(RootPath);

        [ObservableProperty]
        private string _searchText = string.Empty;

        /// <summary>現在表示中のフォルダ仮想パス。</summary>
        [ObservableProperty]
        private string _currentPath = RootPath;

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(GoBackCommand))]
        private bool _canGoBack;

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(GoForwardCommand))]
        private bool _canGoForward;

        /// <summary>パンくず(クリック可能な階層リンク)。</summary>
        public ObservableCollection<BreadcrumbSegment> Breadcrumbs { get; } = new();

        public DirectoryTreeViewModel DirectoryTree { get; }
        public AssetViewModel AssetViewModel { get; }

        public ContentBrowserViewModel(
            ContentBrowserDataService contentBrowserDataService,
            DirectoryTreeViewModel directoryTreeViewModel,
            AssetViewModel assetViewModel)
        {
            _contentBrowserDataService = contentBrowserDataService;
            DirectoryTree = directoryTreeViewModel;
            AssetViewModel = assetViewModel;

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
            Breadcrumbs.Clear();
            Breadcrumbs.Add(new BreadcrumbSegment("Content", RootPath));

            if (string.IsNullOrEmpty(path) || path == RootPath)
            {
                return;
            }

            string current = string.Empty;
            foreach (string part in path.Split('/', StringSplitOptions.RemoveEmptyEntries))
            {
                current += "/" + part;
                Breadcrumbs.Add(new BreadcrumbSegment(part, current));
            }
        }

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

        /// <summary>フォルダ作成・リネームで構成が変わったら左ツリーを再構築して現在位置を選び直す。</summary>
        private void OnFolderStructureChanged()
        {
            DirectoryTree.RefreshPathTree();
            DirectoryTree.SelectPath(CurrentPath);
        }

        partial void OnSearchTextChanged(string value)
        {
            AssetViewModel.SetFilter(value);
        }

        public void Dispose()
        {
            AssetViewModel.Dispose();
            DirectoryTree.Dispose();
        }
    }
}
