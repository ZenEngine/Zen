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

        /// <summary>ステータスバー(下端。長時間処理の進捗)。</summary>
        public StatusBarViewModel StatusBar { get; }

        private readonly ViewportService _viewport;
        private readonly PlayModeService _playMode;
        private readonly IUndoService _undo;
        private readonly ISceneService _scene;
        private readonly IAssetManager _assets;
        private readonly ZenEditor.Core.ZenProject _project;

        /// <summary>開いているプロジェクト名(.znproj のファイル名)。タイトルバー右端に出す。</summary>
        public string ProjectName => _project.Name;

        /// <summary>プロジェクト名のツールチップ(.znproj のパス + 対象エンジン版)。</summary>
        public string ProjectTooltip =>
            string.IsNullOrEmpty(_project.FilePath)
                ? "プロジェクト未指定"
                : $"{_project.FilePath}\nEngineVersion: {(_project.EngineVersion.Length == 0 ? "-" : _project.EngineVersion)}";

        [ObservableProperty]
        public partial IDock? Layout { get; set; }

        /// <summary>ランタイム接続状態(シェルフ表示用)。</summary>
        [ObservableProperty]
        public partial bool IsRuntimeConnected { get; set; }

        public string RuntimeStatusText => IsRuntimeConnected ? "Runtime: Connected" : "Runtime: Stopped";

        partial void OnIsRuntimeConnectedChanged(bool value) => OnPropertyChanged(nameof(RuntimeStatusText));

        /// <summary>実行モードかどうか(PlayModeService の写し)。シェルフの Play/Stop 兼用ボタンの見た目を切り替える。</summary>
        [ObservableProperty]
        public partial bool IsPlaying { get; set; }

        /// <summary>兼用ボタンのグリフ: 編集中は ▶(Play)、実行中は ■(Stop)。</summary>
        public string PlayStopGlyph => IsPlaying ? "■" : "▶";

        public string PlayStopTooltip => IsPlaying
            ? "Stop (スクリプト停止+編集モードへ戻る)"
            : "Play (スクリプト実行開始。ランタイム未起動なら起動)";

        partial void OnIsPlayingChanged(bool value)
        {
            OnPropertyChanged(nameof(PlayStopGlyph));
            OnPropertyChanged(nameof(PlayStopTooltip));
        }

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
            StatusBarViewModel statusBarViewModel,
            IUndoService undoService,
            ISceneService sceneService,
            IAssetManager assetManager,
            ZenEditor.Core.ZenProject project)
        {
            _project = project;
            _viewport = viewportService;
            _playMode = playModeService;
            Toasts = toastHostViewModel;
            StatusBar = statusBarViewModel;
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
            // Play 状態の真実はランタイム(PlayModeService が写しを持つ)。Changed は非 UI スレッドから届き得る。
            _playMode.Changed += () =>
                Dispatcher.UIThread.Post(() => IsPlaying = _playMode.IsPlaying);
            IsPlaying = _playMode.IsPlaying;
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

        /// <summary>シェルフの Play/Stop 兼用ボタン。編集中は実行開始(ランタイム未起動なら起動してから)、
        /// 実行中は停止して編集モードへ戻る。ランタイムプロセス自体は維持する
        /// (起動/停止は Viewport メニューの Launch/Stop Runtime)。</summary>
        [RelayCommand]
        private void TogglePlay()
        {
            if (IsPlaying)
            {
                _ = _playMode.StopAsync();
            }
            else
            {
                _ = _playMode.PlayAsync();
            }
        }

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

        /// <summary>Save All: アクティブレベル(dirty なら)+ AssetManager が dirty と知る全アセットを保存する。
        /// レベルは document が dirty の真実なので別途見る。ロード済みでない dirty id は保存対象外(存在しない)。</summary>
        [RelayCommand]
        private void SaveAll()
        {
            var targets = new System.Collections.Generic.List<Asset>();
            var seen = new System.Collections.Generic.HashSet<AssetId>();
            if (_scene.ActiveDocument is { IsDirty: true } doc && seen.Add(doc.Asset.AssetId))
            {
                targets.Add(doc.Asset);
            }
            foreach (AssetId id in _assets.DirtyAssets)
            {
                if (seen.Add(id) && _assets.TryGetUntyped(new AssetHandle(id), out Asset asset))
                {
                    targets.Add(asset);
                }
            }
            if (targets.Count > 0)
            {
                _ = SaveManyAsync(targets);
            }
        }

        private async System.Threading.Tasks.Task SaveManyAsync(System.Collections.Generic.List<Asset> targets)
        {
            foreach (Asset asset in targets)
            {
                await SaveActiveAsync(asset); // 1 件の失敗で残りを止めない(各自ログ)
            }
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
