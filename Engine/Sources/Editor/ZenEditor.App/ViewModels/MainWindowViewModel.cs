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
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI.Panes;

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
        private readonly IUndoRedo _undo;
        private readonly ISceneService _scene;
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry? _registry;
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

        /// <summary>まだファイルを持たないレベルの見出し(初回起動・New Level 直後)。</summary>
        public const string UntitledLevelTitle = "Untitled";

        /// <summary>常設(レベル)タブの見出し = アクティブなレベルのアセット名。未保存(ファイル無し)なら "Untitled"。</summary>
        [ObservableProperty]
        public partial string LevelTabTitle { get; set; } = UntitledLevelTitle;

        /// <summary>常設(レベル)タブの未保存印(見出し横の *)。アクティブなレベルの編集セッションの dirty に追従。</summary>
        [ObservableProperty]
        public partial bool IsLevelDirty { get; set; }

        private EntityDocument? _dirtyTrackedDocument;
        private readonly System.Action<bool> _onLevelDirtyChanged;

        /// <summary>アクティブなレベルが替わったら dirty 購読を付け替える(旧ドキュメントの購読は解く)。</summary>
        private void TrackLevelDirty()
        {
            EntityDocument? doc = _scene.ActiveDocument;
            if (!ReferenceEquals(doc, _dirtyTrackedDocument))
            {
                if (_dirtyTrackedDocument != null)
                {
                    _dirtyTrackedDocument.DirtyChanged -= _onLevelDirtyChanged;
                }
                _dirtyTrackedDocument = doc;
                if (doc != null)
                {
                    doc.DirtyChanged += _onLevelDirtyChanged;
                }
            }
            IsLevelDirty = doc?.IsDirty ?? false;
        }

        private void RefreshLevelTabTitle()
        {
            // ファイルを持たない(id 無効)レベルは名称未設定。持つならレジストリ上のファイル名(リネーム追従・確実)、
            // 索引未反映ならアセット内 Name。
            string? name = null;
            if (_scene.ActiveSceneId.IsValid)
            {
                if (_registry != null && _registry.TryGetAsset(_scene.ActiveSceneId, out AssetRecord record))
                {
                    name = System.IO.Path.GetFileNameWithoutExtension(record.Path);
                }
                name ??= _scene.ActiveScene?.Name;
            }
            LevelTabTitle = string.IsNullOrWhiteSpace(name) ? UntitledLevelTitle : name;
        }

        /// <summary>起動直後にレベルが無ければ名称未設定の空レベルを用意する(Save で「名前を付けて保存」へ)。</summary>
        public void EnsureUntitledLevel()
        {
            if (_scene.ActiveDocument is null)
            {
                _scene.NewEmptyScene(UntitledLevelTitle);
            }
        }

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

        /// <summary>操作対象が実行中で Pause/Step を送れるか(PlayModeService の写し)。</summary>
        [ObservableProperty]
        public partial bool CanPauseOrStep { get; set; }

        partial void OnCanPauseOrStepChanged(bool value)
        {
            TogglePauseCommand.NotifyCanExecuteChanged();
            StepCommand.NotifyCanExecuteChanged();
        }

        /// <summary>デバッグ用 Pause の要求があるか(予約を含む。PlayModeService の写し)。⏸ ボタンの押下状態。</summary>
        [ObservableProperty]
        public partial bool IsPauseRequested { get; set; }

        /// <summary>実際に止まっているか。要求ありで false = 予約(準備完了で止まる)。</summary>
        [ObservableProperty]
        public partial bool IsPauseEffective { get; set; }

        /// <summary>予約中(準備完了で止まる)。⏸ ボタンを予約の見た目にする。</summary>
        public bool IsPauseReserved => IsPauseRequested && !IsPauseEffective;

        public string PauseTooltip => IsPauseReserved
            ? "Pause 予約中(準備が完了したら止まります)。押すと取り消し(Pause キー)"
            : IsPauseRequested
                ? "再開 (Pause キー)"
                : "一時停止 (Pause キー。デバッグ用: ゲームの時間・スクリプト・物理を止める)";

        partial void OnIsPauseRequestedChanged(bool value)
        {
            OnPropertyChanged(nameof(IsPauseReserved));
            OnPropertyChanged(nameof(PauseTooltip));
        }

        partial void OnIsPauseEffectiveChanged(bool value)
        {
            OnPropertyChanged(nameof(IsPauseReserved));
            OnPropertyChanged(nameof(PauseTooltip));
        }

        /// <summary>シェルフの ⏸: 操作対象の一時停止 / 解除(実行中だけ)。</summary>
        [RelayCommand(CanExecute = nameof(CanPauseOrStep))]
        private void TogglePause() => _ = _playMode.TogglePauseAsync();

        /// <summary>シェルフの ⏭: 操作対象を 1 フレーム進める(Pause していなければ Pause してから)。</summary>
        [RelayCommand(CanExecute = nameof(CanPauseOrStep))]
        private void Step() => _ = _playMode.StepAsync();

        /// <summary>複数開けるペインの型別 lease 工場を、DockFactory が扱う object 版へ包む。</summary>
        private sealed class ObjectPaneFactory<T> : IPaneFactory<object> where T : class
        {
            private readonly IPaneFactory<T> _inner;
            public ObjectPaneFactory(IPaneFactory<T> inner) { _inner = inner; }
            public PaneLease<object> Create()
            {
                PaneLease<T> lease = _inner.Create();
                return new PaneLease<object>(lease.Value, lease);
            }
        }

        public MainWindowViewModel(
            IPaneFactory<SceneOutlinerViewModel> sceneOutlinerFactory,
            IPaneFactory<ContentBrowserViewModel> contentBrowserFactory,
            DetailPanelViewModel detailPanelViewModel,
            LogPanelViewModel logPanelViewModel,
            HistoryPanelViewModel historyPanelViewModel,
            ViewportViewModel viewportViewModel,
            ViewportService viewportService,
            PlayModeService playModeService,
            ToastHostViewModel toastHostViewModel,
            StatusBarViewModel statusBarViewModel,
            IUndoRedo undoService,
            ISceneService sceneService,
            IAssetManager assetManager,
            ZenEditor.Core.ZenProject project,
            IAssetRegistry? assetRegistry = null,
            TerrainToolPanelViewModel? terrainToolPanelViewModel = null,
            ZenEditor.Ipc.RuntimeChannel? runtimeChannel = null,
            StandaloneLaunchService? standaloneLaunch = null)
        {
            _registry = assetRegistry;
            _project = project;
            _viewport = viewportService;
            _playMode = playModeService;
            Toasts = toastHostViewModel;
            StatusBar = statusBarViewModel;
            _undo = undoService;
            _scene = sceneService;
            _assets = assetManager;
            _onLevelDirtyChanged = dirty => Dispatcher.UIThread.Post(() => IsLevelDirty = dirty);
            _scene.ActiveSceneChanged += () => Dispatcher.UIThread.Post(() =>
            {
                RefreshLevelTabTitle();
                TrackLevelDirty();
            });
            RefreshLevelTabTitle();
            TrackLevelDirty();
            _undo.Changed += OnUndoChanged;
            _viewport.StateChanged += () =>
                Dispatcher.UIThread.Post(() => IsRuntimeConnected = _viewport.IsRunning);
            IsRuntimeConnected = _viewport.IsRunning;
            // Play 状態の真実はランタイム(PlayModeService が写しを持つ)。Changed は非 UI スレッドから届き得る。
            _playMode.Changed += () => Dispatcher.UIThread.Post(CopyPlayState);
            CopyPlayState();
            InitializeRuntimeTargets(runtimeChannel, standaloneLaunch);
            // 具象 DockFactory.CreateLayout() は非 null の IRootDock を返す(IFactory 経由だと nullable 扱い)。
            // 具象ローカルで受けて InitLayout へ渡し、CS8604(null 渡しの可能性)を防ぐ。
            var factory = new DockFactory(
                new ObjectPaneFactory<SceneOutlinerViewModel>(sceneOutlinerFactory),
                new ObjectPaneFactory<ContentBrowserViewModel>(contentBrowserFactory),
                detailPanelViewModel, logPanelViewModel, historyPanelViewModel, viewportViewModel, terrainToolPanelViewModel);
            Factory = factory;
            IRootDock layout = factory.CreateLayout();
            Layout = layout;
            factory.InitLayout(layout);
        }

        /// <summary>Play / Pause の状態を PlayModeService(ランタイムの写し)から写す。</summary>
        private void CopyPlayState()
        {
            IsPlaying = _playMode.IsPlaying;
            IsPauseRequested = _playMode.IsPauseRequested;
            IsPauseEffective = _playMode.IsPauseEffective;
            CanPauseOrStep = _playMode.CanPauseOrStep;
        }

        private IUndoRedo? _tabUndo;

        /// <summary>
        /// アクティブなアセットタブの Undo 履歴(<c>IEditorTabDocument.UndoHistory</c>)。null = レベルのタブ / 持たないタブ。
        /// 設定されている間、Undo / Redo(Ctrl+Z・メニュー・ツールバー)はこちらへ届く。窓がアクティブタブの変化で書く。
        /// </summary>
        public IUndoRedo? TabUndoHistory
        {
            get => _tabUndo;
            set
            {
                if (ReferenceEquals(_tabUndo, value))
                {
                    return;
                }
                if (_tabUndo != null)
                {
                    _tabUndo.Changed -= OnUndoChanged;
                }
                _tabUndo = value;
                if (_tabUndo != null)
                {
                    _tabUndo.Changed += OnUndoChanged;
                }
                OnUndoChanged();
            }
        }

        /// <summary>今の Undo の宛先(アクティブなアセットタブの履歴、無ければレベル)。</summary>
        private IUndoRedo CurrentUndo => _tabUndo ?? _undo;

        private void OnUndoChanged()
        {
            UndoCommand.NotifyCanExecuteChanged();
            RedoCommand.NotifyCanExecuteChanged();
        }

        private bool CanUndo => CurrentUndo.CanUndo;
        private bool CanRedo => CurrentUndo.CanRedo;

        [RelayCommand(CanExecute = nameof(CanUndo))]
        private void Undo() => CurrentUndo.Undo();

        [RelayCommand(CanExecute = nameof(CanRedo))]
        private void Redo() => CurrentUndo.Redo();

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
            if (_scene.ActiveDocument is not { } doc)
            {
                return;
            }
            // まだファイルを持たないレベル(初回起動の Untitled 等)は、dirty に関わらず「名前を付けて保存」。
            if (!_scene.ActiveSceneId.IsValid)
            {
                _ = SaveLevelAsAsync();
                return;
            }
            if (doc.IsDirty)
            {
                _ = SaveActiveAsync(doc.Asset);
            }
        }

        private static Avalonia.Controls.Window? OwnerWindow =>
            (Avalonia.Application.Current?.ApplicationLifetime as Avalonia.Controls.ApplicationLifetimes.IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        /// <summary>名前と保存先を聞いて新規ファイルとして書き出し、開いているレベルをその id に付け替える。</summary>
        private async System.Threading.Tasks.Task SaveLevelAsAsync()
        {
            string initialName = _scene.ActiveScene?.Name is { Length: > 0 } n ? n : UntitledLevelTitle;
            ZenEditor.UI.SaveAsDialog.Result? result = await ZenEditor.UI.SaveAsDialog.ShowAsync(
                OwnerWindow, "Save Level As", initialName, ZenEditor.Core.EditorPaths.ContentVirtualRoot);
            if (result is not { } r)
            {
                return;
            }
            try
            {
                string? path = await _scene.SaveActiveSceneAsAsync(r.FolderVirtual, r.BaseName);
                if (path == null)
                {
                    System.Diagnostics.Debug.WriteLine($"[Shelf] Save As failed: folder '{r.FolderVirtual}' not found or write failed");
                }
            }
            catch (System.Exception ex)
            {
                System.Diagnostics.Debug.WriteLine($"[Shelf] Save As failed: {ex}");
            }
        }

        /// <summary>
        /// 未保存の編集(終了・再起動の前に聞く対象)。Save All と同じ集合を見る
        /// (片方だけ見ると「保存したのにまだ聞かれる」「聞かれずに消える」になる)。
        /// </summary>
        public System.Collections.Generic.IReadOnlyList<UnsavedItem> UnsavedChangesSnapshot() =>
            UnsavedChanges.Collect(_scene, _assets, NameOfAsset);

        /// <summary>
        /// Save All を実行して**完了まで待つ**(終了前の保存用)。fire-and-forget の <see cref="SaveAllCommand"/> と違い、
        /// 書き終わる前にプロセスが落ちないようにするためこちらを使う。戻り値 = 未保存が残っていないか。
        /// </summary>
        public async System.Threading.Tasks.Task<bool> SaveAllAsync()
        {
            System.Collections.Generic.List<Asset> targets = CollectSaveTargets(out bool needsSaveAs);
            if (needsSaveAs)
            {
                // 名前未定のレベルは先に「名前を付けて保存」を**待つ**(ここを待たないと、ダイアログが
                // 出ている間に終了が進んでレベルが消える)。キャンセルされたら未保存のまま残る。
                await SaveLevelAsAsync();
            }
            await SaveManyAsync(targets);
            return UnsavedChangesSnapshot().Count == 0;
        }

        /// <summary>
        /// 選んだ未保存の編集だけを保存して**完了まで待つ**(終了前の確認で、チェックした行だけ保存する)。選ばなかったものは
        /// 触らない(終了すれば破棄される)。戻り値 = 選んだものが全部保存できたか(名前を付けて保存のキャンセル・書き込み失敗で false)。
        /// </summary>
        public async System.Threading.Tasks.Task<bool> SaveSelectedAsync(System.Collections.Generic.IReadOnlyList<UnsavedItem> selected)
        {
            bool includeLevel = false;
            var ids = new System.Collections.Generic.HashSet<AssetId>();
            foreach (UnsavedItem item in selected)
            {
                if (item.IsLevel)
                {
                    includeLevel = true;
                }
                else
                {
                    ids.Add(item.Id);
                }
            }
            System.Collections.Generic.List<Asset> targets = CollectSaveTargets(out bool needsSaveAs, includeLevel, ids);
            if (needsSaveAs)
            {
                await SaveLevelAsAsync(); // 名前未定のレベル(待つ理由は SaveAllAsync と同じ)
            }
            await SaveManyAsync(targets);
            foreach (UnsavedItem remaining in UnsavedChangesSnapshot())
            {
                if (remaining.IsLevel ? includeLevel : ids.Contains(remaining.Id))
                {
                    return false; // 選んだのに保存できなかったものがある
                }
            }
            return true;
        }

        /// <summary>終了時の一覧の補足(仮想パス。名前未定のレベルはその旨)。</summary>
        public string DescribeUnsaved(UnsavedItem item)
        {
            if (item.IsLevel && !item.Id.IsValid)
            {
                return "レベル(未保存の新規。保存すると名前を聞きます)";
            }
            string? path = _registry != null && _registry.TryGetAsset(item.Id, out AssetRecord record) ? record.Path : null;
            return item.IsLevel ? $"レベル  {path}" : path ?? item.Id.ToString();
        }

        /// <summary>id → 表示名。レジストリのファイル名(リネーム追従)→ アセット内 Name の順。</summary>
        private string? NameOfAsset(AssetId id)
        {
            if (_registry != null && _registry.TryGetAsset(id, out AssetRecord record))
            {
                return System.IO.Path.GetFileNameWithoutExtension(record.Path);
            }
            return _scene.ActiveSceneId == id ? _scene.ActiveScene?.Name : null;
        }

        /// <summary>Save All: アクティブレベル(dirty なら)+ AssetManager が dirty と知る全アセットを保存する。
        /// レベルは document が dirty の真実なので別途見る。ロード済みでない dirty id は保存対象外(存在しない)。</summary>
        [RelayCommand]
        private void SaveAll()
        {
            System.Collections.Generic.List<Asset> targets = CollectSaveTargets(out bool needsSaveAs);
            if (needsSaveAs)
            {
                _ = SaveLevelAsAsync(); // 未保存レベルは名前を付けて保存(他アセットは続けて保存)
            }
            if (targets.Count > 0)
            {
                _ = SaveManyAsync(targets);
            }
        }

        /// <param name="needsSaveAs">名前未定のレベルが dirty = 「名前を付けて保存」が要る(呼び出し側が待つか決める)。</param>
        /// <param name="includeLevel">アクティブレベルを対象にするか(既定 = する)。</param>
        /// <param name="only">レベル以外のアセットをこの id に絞る(null = dirty な全部)。</param>
        private System.Collections.Generic.List<Asset> CollectSaveTargets(out bool needsSaveAs,
            bool includeLevel = true, System.Collections.Generic.IReadOnlySet<AssetId>? only = null)
        {
            needsSaveAs = false;
            var targets = new System.Collections.Generic.List<Asset>();
            var seen = new System.Collections.Generic.HashSet<AssetId>();
            if (_scene.ActiveDocument is { IsDirty: true } doc && seen.Add(doc.Asset.AssetId) && includeLevel)
            {
                if (!_scene.ActiveSceneId.IsValid)
                {
                    needsSaveAs = true;
                }
                else
                {
                    targets.Add(doc.Asset);
                }
            }
            foreach (AssetId id in _assets.DirtyAssets)
            {
                if (seen.Add(id) && (only == null || only.Contains(id)) && _assets.TryGetUntyped(new AssetHandle(id), out Asset asset))
                {
                    targets.Add(asset);
                }
            }
            return targets;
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

        /// <summary>パネルを表示(隠れていれば復帰・浮いていれば再ドック・見えていればアクティブ化)。</summary>
        public void ShowPanel(string panelId) => (Factory as DockFactory)?.ShowTool(panelId);

        /// <summary>Outliner / Content Browser の追加ペインを開く(Window メニュー)。</summary>
        public void OpenExtraPane(string kind) => (Factory as DockFactory)?.OpenExtraPane(kind);

        /// <summary>
        /// ドックレイアウトを既定状態に作り直す。旧レイアウトが所有していたペイン寿命(Outliner / Content Browser の
        /// VM スコープ)は浮き窓・隠し・ピン留めも含めて先に回収する。singleton VM は触らない(新レイアウトで再利用)。
        /// </summary>
        public void ResetLayout()
        {
            if (Layout is IRootDock old && Factory is DockFactory df)
            {
                df.CloseFloatingWindows(old);
                DockFactory.DisposeOwnedPanes(old);
            }
            Layout = Factory.CreateLayout();
            Factory.InitLayout(Layout!);
        }
    }
}
