using System.Collections.Generic;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.App.Viewport;
using ZenEditor.Controls;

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

        /// <summary>表示モード(メインの一覧からグローバル系統のパストレーサを除いた per-view セット)。</summary>
        private static readonly IReadOnlyList<(string Name, int ViewMode)> Modes = new (string, int)[]
        {
            ("Lit", 0),
            ("Wireframe", 6),
            ("Albedo", 2),    // ViewMode.BaseColor
            ("Normal", 3),    // ViewMode.WorldNormal
            ("Roughness", 4),
            ("Metallic", 5),
            ("Depth", 7),
            ("SSAO", 8),
            ("SceneColorHDR", 9),
            ("Pipeline Attribution", 16),
        };

        /// <summary>ComboBox に出す表示名(index は <see cref="Modes"/> と一致)。</summary>
        public IReadOnlyList<string> ViewModes { get; } = Modes.Select(m => m.Name).ToArray();

        [ObservableProperty]
        public partial int SelectedViewModeIndex { get; set; }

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
            // ペイン側の既定値(4 分割時=軸ビュー+ワイヤーフレーム)から表示を初期化する。
            // ここで 0 を入れると setter がペインの既定を上書きしてしまう。
            int modeIndex = 0;
            for (int i = 0; i < Modes.Count; i++)
            {
                if (Modes[i].ViewMode == pane.ViewModeValue)
                {
                    modeIndex = i;
                    break;
                }
            }
            SelectedViewModeIndex = modeIndex;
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

        partial void OnSelectedViewModeIndexChanged(int value)
        {
            if (value < 0 || value >= Modes.Count)
            {
                return;
            }
            _pane.ViewModeValue = Modes[value].ViewMode;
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
