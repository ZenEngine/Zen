using System.Collections.Generic;
using System.Linq;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.App.Viewport;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// ビューポートパネルの ViewModel。表示モード(per-view の viewport.viewmode。可視化含む単一系統)の
    /// 選択とプレースホルダ表示状態を持つ。
    /// ランタイムとのやり取り(IPC・埋め込みホストの管理)は <see cref="ViewportService"/> に委譲し、
    /// View(ViewportView)にはサービス依存を持たせない。
    /// </summary>
    public sealed partial class ViewportViewModel : ObservableObject
    {
        private readonly ViewportService _viewport;
        private readonly ZenEditor.Core.Services.ISceneAssetSpawner[] _spawners;
        private readonly ZenEditor.Core.Services.ISelectionService? _selection;

        /// <summary>
        /// 表示モード(ネスト式メニュー。ツリーは <see cref="ViewModeMenuViewModel.BuildSceneModes"/>)。2 系統を運ぶ:
        ///  - 表示モード = per-view の ViewMode(viewport.viewmode。C++ RenderViewSettings.viewMode。
        ///    バッファ可視化 Depth/SSAO/… も同じ enum に統合済み。**メインビューポートだけに効く** —
        ///    プレビュー窓/サムネイルは各自の per-view 設定を持つ)
        ///  - Path Traced(ViewMode &lt; 0 の番兵)= 別系統 r.PathTracer(グローバル CVar)
        /// 選択時は他系統を必ず解除する(混線防止)。
        /// </summary>
        public ViewModeMenuViewModel ViewModeMenu { get; }

        /// <summary>床グリッド(viewport.grid)の表示。状態の真実は <see cref="ViewportService"/>(メニューと共有)。</summary>
        [ObservableProperty]
        public partial bool IsGridVisible { get; set; }

        /// <summary>エディタ開発アイコン(viewport.icons)の表示。状態の真実は <see cref="ViewportService"/>。</summary>
        [ObservableProperty]
        public partial bool IsEditorIconsVisible { get; set; }

        /// <summary>ギズモ軸空間(gizmo.space。false=World / true=Local)。状態の真実は <see cref="ViewportService"/>。</summary>
        [ObservableProperty]
        public partial bool IsGizmoLocal { get; set; }

        /// <summary>
        /// カメラ速度段階(camera.speed 1..8。ツールバーのスライダ)。状態の真実は <see cref="ViewportService"/>
        /// (ビューポート内 RMB+ホイールの変更はランタイムから通知されて追従する)。double なのは Slider バインド用。
        /// </summary>
        [ObservableProperty]
        public partial double CameraSpeed { get; set; }

        // ギズモ操作モード(0=Translate 1=Rotate 2=Scale 3=Select)。状態の真実は ViewportService。
        // ツールバーのモードボタンのハイライト用(排他=ラジオ的なので個別 bool を計算で出す)。
        public bool IsGizmoSelect => _viewport.GizmoMode == 3;
        public bool IsGizmoTranslate => _viewport.GizmoMode == 0;
        public bool IsGizmoRotate => _viewport.GizmoMode == 1;
        public bool IsGizmoScale => _viewport.GizmoMode == 2;

        /// <summary>メインビューポートの 4 分割(エディタ側スプリッタレイアウト)。状態の真実は <see cref="ViewportService"/>。</summary>
        [ObservableProperty]
        public partial bool IsViewportSplit { get; set; }

        /// <summary>追加ペイン(右上/左下/右下)の VM。分割 OFF でも生成しておく(View の DataContext 固定)。</summary>
        public SceneViewportPaneViewModel PaneTopRight { get; }
        public SceneViewportPaneViewModel PaneBottomLeft { get; }
        public SceneViewportPaneViewModel PaneBottomRight { get; }

        /// <summary>最大化中のペイン(-1=なし、0=メイン、1..3=追加ペイン)。View がレイアウトに使う。</summary>
        [ObservableProperty]
        public partial int MaximizedPaneIndex { get; set; } = -1;

        /// <summary>メインペインの最大化ボタン(分割中のみ表示)のグリフ。</summary>
        public string MainMaximizeGlyph => MaximizedPaneIndex == 0 ? "" : ""; // BackToWindow / FullScreen

        /// <summary>メインペインの最大化トグル。</summary>
        [RelayCommand]
        private void ToggleMainMaximize() => _viewport.ToggleMaximizedPane(0);

        /// <summary>ランタイム未接続(埋め込みなし)のときに表示するプレースホルダの可視状態。</summary>
        [ObservableProperty]
        public partial bool IsPlaceholderVisible { get; set; } = true;

        /// <summary>プレースホルダの案内文。exe 未解決なら起動不可の旨を出す。</summary>
        public string PlaceholderText { get; }

        public ViewportViewModel(
            ViewportService viewport,
            IEnumerable<ZenEditor.Core.Services.ISceneAssetSpawner>? spawners = null,
            ZenEditor.Core.Services.ISelectionService? selection = null)
        {
            _viewport = viewport;
            _spawners = spawners?.ToArray() ?? System.Array.Empty<ZenEditor.Core.Services.ISceneAssetSpawner>();
            _selection = selection;
            ViewModeMenu = new ViewModeMenuViewModel(
                ViewModeMenuViewModel.BuildSceneModes(includePathTracer: true), ApplyViewMode);
            PlaceholderText = viewport.HasRuntimeExe
                ? "Launching runtime…"
                : "Runtime exe not found. Build a config (debug/profile/retail).";

            // 接続状態はサービスが集約する(埋め込みホストのイベント由来 = 非 UI スレッドあり)。
            viewport.StateChanged += OnViewportStateChanged;
            IsPlaceholderVisible = !viewport.IsRunning;

            // グリッド表示はメニュー(Viewport → Show Grid)とツールバーの二経路で切り替わるため、
            // サービス側の変化を受けて自分の複製を追従させる(逆方向は OnIsGridVisibleChanged)。
            IsGridVisible = viewport.IsGridVisible;
            viewport.GridVisibilityChanged += OnGridVisibilityChanged;

            // 開発アイコン(ライト/プローブ等のビルボード)もグリッドと同じ二経路共有。
            IsEditorIconsVisible = viewport.IsEditorIconsVisible;
            viewport.EditorIconsVisibilityChanged += OnEditorIconsVisibilityChanged;

            // ギズモ軸空間はメニュー / ツールバー / ビューポートの X キーの三経路(すべてサービスへ集約)。
            IsGizmoLocal = viewport.IsGizmoLocal;
            viewport.GizmoSpaceChanged += OnGizmoSpaceChanged;
            viewport.TerrainBrushChanged += OnTerrainBrushChanged;

            // ギズモ操作モードはツールバー / ビューポートの Q/W/E/R キーの二経路(すべてサービスへ集約)。
            viewport.GizmoModeChanged += OnGizmoModeChanged;

            // カメラ速度はツールバーのスライダ / ビューポートの RMB+ホイールの二経路(サービスへ集約)。
            CameraSpeed = viewport.CameraSpeed;
            viewport.CameraSpeedChanged += OnCameraSpeedChanged;

            // 4 分割(エディタ側スプリッタレイアウト)。追加ペインの窓開閉はサービスが行う。
            IsViewportSplit = viewport.IsViewportSplit;
            viewport.ViewportSplitChanged += OnViewportSplitChanged;
            MaximizedPaneIndex = viewport.MaximizedPane;
            viewport.MaximizedPaneChanged += () => Dispatcher.UIThread.Post(() =>
            {
                MaximizedPaneIndex = _viewport.MaximizedPane;
                OnPropertyChanged(nameof(MainMaximizeGlyph));
            });
            PaneTopRight = new SceneViewportPaneViewModel(viewport, viewport.ScenePanes[0]);
            PaneBottomLeft = new SceneViewportPaneViewModel(viewport, viewport.ScenePanes[1]);
            PaneBottomRight = new SceneViewportPaneViewModel(viewport, viewport.ScenePanes[2]);
        }

        /// <summary>
        /// ツールバー「表示 ▾」ドロップダウン(チェック式)の項目を組む。
        /// 将来の show flag はここに 1 行足すだけ(描画は View 側の SearchPalette が担う)。
        /// 状態の真実は各プロパティ(<see cref="IsGridVisible"/> 等)なので、
        /// メニュー(Viewport → Show Grid)との共有経路(GridVisibilityChanged 購読)もそのまま効く。
        /// 開くたびに呼ばれる=チェック表示は常に最新。
        /// </summary>
        public IReadOnlyList<SearchPaletteItem> BuildShowFlagItems()
        {
            List<SearchPaletteItem> items = new(BuildEditorShowFlagItems());
            // 描画機能(per-view の RenderViewSettings.showFlags)。ポストプロセスとライティング機能を
            // カテゴリ(Detail)で分けて 1 枚のパレットに並べる = 検索で直接引ける。
            // r.* の CVar とは AND なので、CVar 側で切ってある機能はここを立てても出ない。
            foreach (ViewportShowFlagInfo info in ViewportShowFlagCatalog.PostProcess)
            {
                ViewportShowFlagInfo captured = info;
                items.Add(new SearchPaletteItem
                {
                    DisplayName = captured.DisplayName,
                    Detail = "ポストプロセス",
                    GetIsChecked = () => _viewport.IsShown(captured.Flag),
                    SetIsChecked = v => _viewport.SetShowFlag(captured.Flag, v),
                });
            }
            foreach (ViewportShowFlagInfo info in ViewportShowFlagCatalog.LightingFeatures)
            {
                ViewportShowFlagInfo captured = info;
                items.Add(new SearchPaletteItem
                {
                    DisplayName = captured.DisplayName,
                    Detail = "ライティング機能",
                    GetIsChecked = () => _viewport.IsShown(captured.Flag),
                    SetIsChecked = v => _viewport.SetShowFlag(captured.Flag, v),
                });
            }
            return items;
        }

        /// <summary>エディタ描画物(グリッド/アイコン/デバッグ表示)のショーフラグ。</summary>
        private IReadOnlyList<SearchPaletteItem> BuildEditorShowFlagItems() => new[]
        {
            new SearchPaletteItem
            {
                DisplayName = "グリッド",
                Detail = "エディタ",
                GetIsChecked = () => IsGridVisible,
                SetIsChecked = v => IsGridVisible = v,
            },
            new SearchPaletteItem
            {
                DisplayName = "アイコン",
                Detail = "エディタ",
                GetIsChecked = () => IsEditorIconsVisible,
                SetIsChecked = v => IsEditorIconsVisible = v,
            },
            // GI プローブのデバッグ球(r.GI.ShowProbes)。Build ▸ Build Lighting の結果確認用。
            new SearchPaletteItem
            {
                DisplayName = "GI プローブ球",
                Detail = "エディタ",
                GetIsChecked = () => _viewport.IsGiProbesVisible,
                SetIsChecked = v => _viewport.SetGiProbesVisible(v),
            },
            // MPH: オクルージョン判定の赤塗り(r.VisBuffer.OcclusionDebug)。MPH ▸ Meshlet ビューと併用。
            new SearchPaletteItem
            {
                DisplayName = "オクルージョン赤塗り (MPH)",
                Detail = "エディタ",
                GetIsChecked = () => _viewport.IsOcclusionDebug,
                SetIsChecked = v => _viewport.SetOcclusionDebug(v),
            },
        };

        /// <summary>PIX の GPU フレームキャプチャ(gpu.capture)。--attachPIX 起動時のみ有効。</summary>
        [RelayCommand]
        private void CapturePix() => _viewport.CapturePixFrame();

        /// <summary>地形の侵食ベイク(Procedural 層 "Erosion" へ書く。1 回 = Undo 1 段)。</summary>
        [RelayCommand]
        private void BakeTerrainErosion() => _viewport.BakeTerrainErosion();

        // ---- 地形ブラシ(ツールバーのトグル + パラメータ。状態の真実は ViewportService.TerrainBrush)----

        public bool IsTerrainBrushEnabled
        {
            get => _viewport.TerrainBrush.Enabled;
            set => _viewport.SetTerrainBrushEnabled(value);
        }
        public bool IsBrushRaise => _viewport.TerrainBrush.Mode == 0;
        public bool IsBrushLower => _viewport.TerrainBrush.Mode == 1;
        public bool IsBrushFlatten => _viewport.TerrainBrush.Mode == 2;
        public double BrushRadius
        {
            get => _viewport.TerrainBrush.Radius;
            set => _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Radius = (float)System.Math.Clamp(value, 0.25, 256.0) });
        }
        public double BrushStrength
        {
            get => _viewport.TerrainBrush.Strength;
            set => _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Strength = (float)System.Math.Clamp(value, 0.001, 50.0) });
        }
        public double BrushHardness
        {
            get => _viewport.TerrainBrush.Hardness;
            set => _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Hardness = (float)System.Math.Clamp(value, 0.0, 1.0) });
        }
        public double BrushTargetHeight
        {
            get => _viewport.TerrainBrush.TargetHeight;
            set => _viewport.SetTerrainBrush(_viewport.TerrainBrush with { TargetHeight = (float)value });
        }

        /// <summary>地形ブラシのモード(CommandParameter = 0 Raise / 1 Lower / 2 Flatten)。</summary>
        [RelayCommand]
        private void SetBrushMode(string? mode)
        {
            if (byte.TryParse(mode, out byte value))
            {
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Mode = value });
            }
        }

        private void OnTerrainBrushChanged() => Dispatcher.UIThread.Post(() =>
        {
            OnPropertyChanged(nameof(IsTerrainBrushEnabled));
            OnPropertyChanged(nameof(IsBrushRaise));
            OnPropertyChanged(nameof(IsBrushLower));
            OnPropertyChanged(nameof(IsBrushFlatten));
            OnPropertyChanged(nameof(BrushRadius));
            OnPropertyChanged(nameof(BrushStrength));
            OnPropertyChanged(nameof(BrushHardness));
            OnPropertyChanged(nameof(BrushTargetHeight));
        });

        /// <summary>ギズモ操作モードのツールバーボタン(CommandParameter = モード値の文字列)。</summary>
        [RelayCommand]
        private void SetGizmoMode(string? mode)
        {
            if (byte.TryParse(mode, out byte value))
            {
                _viewport.SetGizmoMode(value); // 変化時は GizmoModeChanged 経由でハイライトが更新される
            }
        }

        private void OnGizmoModeChanged() => Dispatcher.UIThread.Post(NotifyGizmoModeChanged);

        private void NotifyGizmoModeChanged()
        {
            OnPropertyChanged(nameof(IsGizmoSelect));
            OnPropertyChanged(nameof(IsGizmoTranslate));
            OnPropertyChanged(nameof(IsGizmoRotate));
            OnPropertyChanged(nameof(IsGizmoScale));
        }

        private void ApplyViewMode(int viewMode)
        {
            if (viewMode < 0)
            {
                // パストレーサは別系統(r.PathTracer)。per-view 表示モードを Lit へ戻して有効化する。
                _viewport.SetViewMode(0);
                _viewport.SetPathTracerEnabled(true);
            }
            else
            {
                _viewport.SetPathTracerEnabled(false);
                _viewport.SetViewMode(viewMode);
            }
        }

        partial void OnIsGridVisibleChanged(bool value) => _viewport.SetGridVisible(value);

        private void OnGridVisibilityChanged() =>
            Dispatcher.UIThread.Post(() => IsGridVisible = _viewport.IsGridVisible);

        partial void OnIsEditorIconsVisibleChanged(bool value) => _viewport.SetEditorIconsVisible(value);

        private void OnEditorIconsVisibilityChanged() =>
            Dispatcher.UIThread.Post(() => IsEditorIconsVisible = _viewport.IsEditorIconsVisible);

        partial void OnIsViewportSplitChanged(bool value) => _viewport.SetViewportSplit(value);

        private void OnViewportSplitChanged() =>
            Dispatcher.UIThread.Post(() => IsViewportSplit = _viewport.IsViewportSplit);

        partial void OnIsGizmoLocalChanged(bool value) => _viewport.SetGizmoLocal(value);

        private void OnGizmoSpaceChanged() =>
            Dispatcher.UIThread.Post(() => IsGizmoLocal = _viewport.IsGizmoLocal);

        // Slider は double を吐くので整数段階へ丸めてサービスへ。サービス側でクランプ+同値無視される。
        partial void OnCameraSpeedChanged(double value) =>
            _viewport.SetCameraSpeed((int)System.Math.Round(value));

        private void OnCameraSpeedChanged() =>
            Dispatcher.UIThread.Post(() => CameraSpeed = _viewport.CameraSpeed);

        private void OnViewportStateChanged() =>
            Dispatcher.UIThread.Post(() => IsPlaceholderVisible = !_viewport.IsRunning);

        /// <summary>
        /// 埋め込みホストの受け取り。<see cref="NativeAppHost"/> はネイティブ窓の埋め込みという性質上
        /// View が生成・所有するため、View はこの仲介メソッドを呼ぶだけにする(サービスへは触れさせない)。
        /// exe パスの設定や終了時の後始末はサービス側(<see cref="ViewportService.Host"/>)が行う。
        /// </summary>
        public void AttachHost(NativeAppHost host) => _viewport.Host = host;
    
        // ===== アセットドロップ(コンテンツブラウザ → ビューポート) =====
        // 埋め込みランタイム窓の上は airspace の都合で Avalonia が直接は受けられないため、
        // View がドラッグ中だけドロップオーバーレイ窓を重ねる。ドラッグ中はランタイムの
        // 配置プレビュー(ゴースト表示+レイ配置)を駆動し、ドロップ時はその交点 transform で実体化する。

        /// <summary>ドラッグ中のペイロードを受け取れるか。</summary>
        public bool CanDropAssets(string? payload) =>
            ZenEditor.Core.Services.AssetDragPayload.Decode(payload)
                .Any(a => _spawners.Any(s => s.CanSpawn(a.TypeId)));

        /// <summary>
        /// ドラッグ移動(オーバーレイ上のカーソル位置。u/v はビューポート正規化 [0,1])。
        /// 初回はランタイムの配置プレビューを開始し、以後はカーソル位置を送る。
        /// </summary>
        public void UpdateAssetDrag(string? payload, double u, double v)
        {
            IReadOnlyList<(AssetId Id, AssetTypeId TypeId)> items =
                ZenEditor.Core.Services.AssetDragPayload.Decode(payload);
            if (items.Count == 0)
            {
                return;
            }
            _viewport.UpdatePlacementPreview(items[0].Id, items[0].TypeId, u, v);
        }

        /// <summary>ドラッグ終了(ドロップ成立/キャンセル問わず)。ランタイムのゴーストを片付ける。</summary>
        public void EndAssetDrag() => _viewport.EndPlacementPreview();

        /// <summary>
        /// アセットペイロードをシーンへ実体化する。1 件でも成功したら true。配置はランタイムの
        /// 配置プレビューが最後に返した交点(無ければ既定=原点)。
        /// </summary>
        public bool DropAssets(string? payload)
        {
            ZenEditor.Core.Services.SpawnPlacement? placement = _viewport.LastPlacement;
            var spawned = new List<object>();
            foreach ((AssetId id, AssetTypeId typeId)
                in ZenEditor.Core.Services.AssetDragPayload.Decode(payload))
            {
                foreach (ZenEditor.Core.Services.ISceneAssetSpawner spawner in _spawners)
                {
                    if (spawner.CanSpawn(typeId)
                        && spawner.Spawn(id, typeId, ZenEditor.Core.Assets.EntityId.None, index: -1, placement)
                            is { } entity)
                    {
                        spawned.Add(entity);
                        break;
                    }
                }
            }
            // 生成 → 選択(共通挙動)。source=null で全 watcher(Outliner/Details/ランタイム)へ反映させる。
            if (spawned.Count > 0)
            {
                _selection?.SetSelection(spawned, source: null);
            }
            return spawned.Count > 0;
        }
}
}
