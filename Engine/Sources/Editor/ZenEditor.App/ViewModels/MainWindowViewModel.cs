using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using Dock.Model.Core;
using Dock.Model.Controls;
using ZenEditor.App.Docking;
using ZenEditor.App.Viewport;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.App.ViewModels
{
    public partial class MainWindowViewModel : ObservableObject
    {
        public IFactory Factory { get; }

        /// <summary>トーストのオーバーレイ(MainWindow 右下に重ねる)。</summary>
        public ToastHostViewModel Toasts { get; }

        private readonly ViewportService _viewport;
        private readonly PlayModeService _playMode;
        private readonly IUndoService _undo;
        private readonly ISceneService _scene;
        private readonly IAssetManager _assets;

        [ObservableProperty]
        public partial IDock? Layout { get; set; }

        /// <summary>ランタイム接続状態(シェルフ表示用)。</summary>
        [ObservableProperty]
        public partial bool IsRuntimeConnected { get; set; }

        public string RuntimeStatusText => IsRuntimeConnected ? "Runtime: Connected" : "Runtime: Stopped";

        partial void OnIsRuntimeConnectedChanged(bool value) => OnPropertyChanged(nameof(RuntimeStatusText));

        public MainWindowViewModel(
            SceneOutlinerViewModel sceneOutlinerViewModel,
            ContentBrowserViewModel contentBrowserViewModel,
            DetailPanelViewModel detailPanelViewModel,
            LogPanelViewModel logPanelViewModel,
            HistoryPanelViewModel historyPanelViewModel,
            ViewportViewModel viewportViewModel,
            ViewportService viewportService,
            PlayModeService playModeService,
            ToastHostViewModel toastHostViewModel,
            IUndoService undoService,
            ISceneService sceneService,
            IAssetManager assetManager)
        {
            _viewport = viewportService;
            _playMode = playModeService;
            Toasts = toastHostViewModel;
            _undo = undoService;
            _scene = sceneService;
            _assets = assetManager;
            _undo.Changed += () =>
            {
                UndoCommand.NotifyCanExecuteChanged();
                RedoCommand.NotifyCanExecuteChanged();
            };
            _viewport.StateChanged += () =>
                Dispatcher.UIThread.Post(() => IsRuntimeConnected = _viewport.IsRunning);
            IsRuntimeConnected = _viewport.IsRunning;
            // 具象 DockFactory.CreateLayout() は非 null の IRootDock を返す(IFactory 経由だと nullable 扱い)。
            // 具象ローカルで受けて InitLayout へ渡し、CS8604(null 渡しの可能性)を防ぐ。
            var factory = new DockFactory(sceneOutlinerViewModel, contentBrowserViewModel, detailPanelViewModel, logPanelViewModel, historyPanelViewModel, viewportViewModel);
            Factory = factory;
            IRootDock layout = factory.CreateLayout();
            Layout = layout;
            factory.InitLayout(layout);
        }

        private bool CanUndo => _undo.CanUndo;
        private bool CanRedo => _undo.CanRedo;

        [RelayCommand(CanExecute = nameof(CanUndo))]
        private void Undo() => _undo.Undo();

        [RelayCommand(CanExecute = nameof(CanRedo))]
        private void Redo() => _undo.Redo();

        /// <summary>シェルフの Play: スクリプト実行を開始する(ランタイム未起動なら起動してから)。</summary>
        [RelayCommand]
        private void Play() => _ = _playMode.PlayAsync();

        /// <summary>シェルフの Stop: スクリプトを停止しレベルを編集時状態へ巻き戻す。
        /// ランタイムプロセスは維持する(起動/停止は Viewport メニューの Launch/Stop Runtime)。</summary>
        [RelayCommand]
        private void Stop() => _ = _playMode.StopAsync();

        /// <summary>シェルフの Save: アクティブなレベルを保存する。
        /// dirty の真実は EntityDocument。保存は型非依存の <see cref="IAssetManager.SaveAsync"/> へ Level アセットを渡す
        /// (LevelAsset.Persisted getter が実体モデルを Capture してシリアライズ)。コンテンツブラウザの保存と同経路。</summary>
        [RelayCommand]
        private void Save()
        {
            if (_scene.ActiveDocument is not { IsDirty: true } doc)
            {
                return;
            }
            _ = SaveActiveAsync(doc.Asset);
        }

        // 保存は非同期。コマンド実行は同期なので fire-and-forget し、失敗はログのみ(UI はブロックしない)。
        private async System.Threading.Tasks.Task SaveActiveAsync(Asset asset)
        {
            try
            {
                await _assets.SaveAsync(asset);
            }
            catch (System.Exception ex)
            {
                System.Diagnostics.Debug.WriteLine($"[Shelf] Save failed: {ex}");
            }
        }

        /// <summary>ドックレイアウトを既定状態に作り直す。</summary>
        public void ResetLayout()
        {
            Layout = Factory.CreateLayout();
            Factory.InitLayout(Layout!);
        }
    }
}
