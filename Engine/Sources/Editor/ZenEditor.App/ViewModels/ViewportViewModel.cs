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
        /// 表示モードの一覧。2 系統を運ぶ:
        ///  - 表示モード = per-view の ViewMode(viewport.viewmode。C++ RenderViewSettings.viewMode。
        ///    バッファ可視化 Depth/SSAO/… も同じ enum に統合済み。**メインビューポートだけに効く** —
        ///    プレビュー窓/サムネイルは各自の per-view 設定を持つ)
        ///  - Path Traced(ViewMode &lt; 0 の番兵)= 別系統 r.PathTracer(グローバル CVar)
        /// 選択時は他系統を必ず解除する(混線防止)。**リスト index と ViewMode 値は一致しない**
        /// (Hi-Z/Meshlet 等の一部デバッグ値は UI に出さない)ため、各エントリが値を明示的に持つ。
        /// </summary>
        private static readonly IReadOnlyList<(string Name, int ViewMode)> Modes = new (string, int)[]
        {
            ("Lit", 0),
            ("Albedo", 2),    // ViewMode.BaseColor
            ("Normal", 3),    // ViewMode.WorldNormal
            ("Roughness", 4),
            ("Metallic", 5),
            ("Depth", 7),
            ("SSAO", 8),
            ("SceneColorHDR", 9),
            // パイプライン帰属: 緑=VisBuffer/メッシュレット 赤=レガシー(=高速経路から落ちた物)暗=背景。
            ("Pipeline Attribution", 16),
            ("Path Traced", -1),
        };

        /// <summary>ComboBox に出す表示名(index は <see cref="Modes"/> と一致)。</summary>
        public IReadOnlyList<string> ViewModes { get; } = Modes.Select(m => m.Name).ToArray();

        /// <summary>選択中の表示モード。変更でランタイムへ viewport.viewmode(per-view)を送る。</summary>
        [ObservableProperty]
        public partial int SelectedViewModeIndex { get; set; }

        /// <summary>床グリッド(viewport.grid)の表示。状態の真実は <see cref="ViewportService"/>(メニューと共有)。</summary>
        [ObservableProperty]
        public partial bool IsGridVisible { get; set; }

        /// <summary>エディタ開発アイコン(viewport.icons)の表示。状態の真実は <see cref="ViewportService"/>。</summary>
        [ObservableProperty]
        public partial bool IsEditorIconsVisible { get; set; }

        /// <summary>ギズモ軸空間(gizmo.space。false=World / true=Local)。状態の真実は <see cref="ViewportService"/>。</summary>
        [ObservableProperty]
        public partial bool IsGizmoLocal { get; set; }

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
        }

        /// <summary>
        /// ツールバー「表示 ▾」ドロップダウン(チェック式)の項目を組む。
        /// 将来の show flag はここに 1 行足すだけ(描画は View 側の SearchPalette が担う)。
        /// 状態の真実は各プロパティ(<see cref="IsGridVisible"/> 等)なので、
        /// メニュー(Viewport → Show Grid)との共有経路(GridVisibilityChanged 購読)もそのまま効く。
        /// 開くたびに呼ばれる=チェック表示は常に最新。
        /// </summary>
        public IReadOnlyList<SearchPaletteItem> BuildShowFlagItems() => new[]
        {
            new SearchPaletteItem
            {
                DisplayName = "グリッド",
                GetIsChecked = () => IsGridVisible,
                SetIsChecked = v => IsGridVisible = v,
            },
            new SearchPaletteItem
            {
                DisplayName = "アイコン",
                GetIsChecked = () => IsEditorIconsVisible,
                SetIsChecked = v => IsEditorIconsVisible = v,
            },
        };

        /// <summary>PIX の GPU フレームキャプチャ(gpu.capture)。--attachPIX 起動時のみ有効。</summary>
        [RelayCommand]
        private void CapturePix() => _viewport.CapturePixFrame();

        partial void OnSelectedViewModeIndexChanged(int value)
        {
            if (value < 0 || value >= Modes.Count)
            {
                return;
            }
            (_, int viewMode) = Modes[value];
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

        partial void OnIsGizmoLocalChanged(bool value) => _viewport.SetGizmoLocal(value);

        private void OnGizmoSpaceChanged() =>
            Dispatcher.UIThread.Post(() => IsGizmoLocal = _viewport.IsGizmoLocal);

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
            IReadOnlyList<(AssetId Id, uint TypeId)> items =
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
            foreach ((AssetId id, uint typeId)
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
