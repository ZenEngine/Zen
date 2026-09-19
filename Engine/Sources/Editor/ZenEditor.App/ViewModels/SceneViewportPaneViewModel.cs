using System.Collections.Generic;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.App.Viewport;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// シーンビューポート追加ペイン(4 分割の右上/左下/右下)の ViewModel。
    /// per-view 設定(表示モード/グリッド/アイコン)の真実は <see cref="ViewportService.SceneViewportPane"/> で、
    /// 変更のたび宣言的全量(SetSceneViewportSettingsMsg)をランタイムへ送る。
    /// パストレーサ(r.PathTracer)はグローバルのためペインの選択肢には出さない。
    /// </summary>
    public sealed partial class SceneViewportPaneViewModel : ObservableObject
    {
        private readonly ViewportService _viewport;
        private readonly ViewportService.SceneViewportPane _pane;

        /// <summary>表示モード(ネスト式。メインのツリーからグローバル系統のパストレーサを除いた per-view セット)。</summary>
        public ViewModeMenuViewModel ViewModeMenu { get; }

        [ObservableProperty]
        public partial bool IsGridVisible { get; set; }

        [ObservableProperty]
        public partial bool IsEditorIconsVisible { get; set; }

        /// <summary>
        /// 視点(軸固定ビュー)の一覧。index = wire の axisView 値(0=自由透視、1..6=軸固定の正射影)。
        /// 軸ビュー中はランタイム側で回転が無効になる(パン+ホイールズームのみ=DCC の正射影ビュー)。
        /// </summary>
        public IReadOnlyList<string> AxisViews { get; } = new[]
        {
            "Perspective", "Top", "Bottom", "Front", "Back", "Left", "Right",
        };

        [ObservableProperty]
        public partial int SelectedAxisViewIndex { get; set; }

        /// <summary>このペインが最大化中か(ボタングリフの切替用)。</summary>
        public bool IsMaximized => _viewport.MaximizedPane == (int)_pane.SessionId;

        /// <summary>最大化ボタンのグリフ(最大化=戻すアイコン)。</summary>
        public string MaximizeGlyph => IsMaximized ? "" : ""; // 戻す(BackToWindow)/ 最大化(FullScreen)

        public SceneViewportPaneViewModel(ViewportService viewport, ViewportService.SceneViewportPane pane)
        {
            _viewport = viewport;
            _pane = pane;
            // ペイン側の既定値(4 分割時=軸ビュー+ワイヤーフレーム)から表示を初期化する
            // (initial 引数 = 外部同期。apply は呼ばれないのでペインの既定を上書きしない)。
            ViewModeMenu = new ViewModeMenuViewModel(
                ViewModeMenuViewModel.BuildSceneModes(includePathTracer: false), ApplyPaneViewMode, pane.ViewModeValue);
            IsGridVisible = pane.ShowGrid;
            IsEditorIconsVisible = pane.ShowEditorIcons;
            SelectedAxisViewIndex = pane.AxisView;
            viewport.MaximizedPaneChanged += () => Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                OnPropertyChanged(nameof(IsMaximized));
                OnPropertyChanged(nameof(MaximizeGlyph));
            });
        }

        /// <summary>このペインの最大化トグル(もう一度で 2x2 へ戻る)。</summary>
        [CommunityToolkit.Mvvm.Input.RelayCommand]
        private void ToggleMaximize() => _viewport.ToggleMaximizedPane((int)_pane.SessionId);

        /// <summary>ペイン View の埋め込みホスト登録(サービスへの仲介。View はサービスに触れない)。</summary>
        public void AttachHost(ExternalHwndHost host) => _viewport.AttachPaneHost(_pane, host);

        /// <summary>
        /// ペインの「表示 ▾」(描画機能のショーフラグ)。メインビューポートと同じカタログを使うが、
        /// 状態は **このペインの per-view 設定**(<see cref="ViewportService.SceneViewportPane.ShowFlags"/>)
        /// なので、4 分割で「左は SSR あり・右は無し」の並置比較ができる。
        /// 開くたびに呼ばれる = チェック表示は常に最新。
        /// グリッド/アイコンはツールバーに独立ボタンがあるのでここには出さない。
        /// </summary>
        public IReadOnlyList<SearchPaletteItem> BuildShowFlagItems()
        {
            List<SearchPaletteItem> items = new();
            foreach (ViewportShowFlagInfo info in ViewportShowFlagCatalog.PostProcess)
            {
                items.Add(MakeItem(info, "ポストプロセス"));
            }
            foreach (ViewportShowFlagInfo info in ViewportShowFlagCatalog.LightingFeatures)
            {
                items.Add(MakeItem(info, "ライティング機能"));
            }
            return items;
        }

        private SearchPaletteItem MakeItem(ViewportShowFlagInfo info, string category) => new()
        {
            DisplayName = info.DisplayName,
            Detail = category,
            GetIsChecked = () => IsShown(info.Flag),
            SetIsChecked = v =>
            {
                _pane.ShowFlags = v ? (_pane.ShowFlags | info.Flag) : (_pane.ShowFlags & ~info.Flag);
                _viewport.PushPaneSettings(_pane);
            },
        };

        /// <summary>親子関係込みの判定(C++ RenderViewSettings::IsShown と同じ規則)。</summary>
        private bool IsShown(ViewportShowFlags flag)
        {
            const ViewportShowFlags postChildren =
                ViewportShowFlags.Bloom | ViewportShowFlags.DepthOfField | ViewportShowFlags.MotionBlur;
            if ((postChildren & flag) != 0 && (_pane.ShowFlags & ViewportShowFlags.PostProcessing) == 0)
            {
                return false;
            }
            return (_pane.ShowFlags & flag) != 0;
        }

        private void ApplyPaneViewMode(int viewMode)
        {
            _pane.ViewModeValue = viewMode;
            _viewport.PushPaneSettings(_pane);
        }

        partial void OnIsGridVisibleChanged(bool value)
        {
            _pane.ShowGrid = value;
            _viewport.PushPaneSettings(_pane);
        }

        partial void OnIsEditorIconsVisibleChanged(bool value)
        {
            _pane.ShowEditorIcons = value;
            _viewport.PushPaneSettings(_pane);
        }

        partial void OnSelectedAxisViewIndexChanged(int value)
        {
            if (value < 0 || value >= AxisViews.Count)
            {
                return;
            }
            _pane.AxisView = value; // index = wire の axisView 値そのもの
            _viewport.PushPaneSettings(_pane);
        }
    }
}
