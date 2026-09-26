using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Markup.Xaml;
using Avalonia.Media;
using ZenEditor.App.ViewModels;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// ビューポートパネル。表示ロジック(表示モード・プレースホルダ)はすべて
    /// <see cref="ViewportViewModel"/> にあり、コードビハインドは
    /// 「View が所有するネイティブ埋め込みホストを VM へ引き渡す」配線だけを行う。
    /// </summary>
    public partial class ViewportView : UserControl
    {
        /// <summary>ビューポートの入力スコープ名(keymap の When が参照する)。</summary>
        public const string ViewportScopeName = "Viewport";

        public ViewportView()
        {
            InitializeComponent();
            // ペインレイアウトが触るコントロールは XAML ロード直後に 1 回だけ型付きで解決して保持する
            // (レイアウト切替のたびの文字列ルックアップをしない)。
            _mainPaneCell = this.FindControl<Panel>("MainPaneCell");
            _splitterVertical = this.FindControl<GridSplitter>("SplitterVertical");
            _splitterHorizontal = this.FindControl<GridSplitter>("SplitterHorizontal");
            _paneCells = new PaneCell[]
            {
                // PaneIndex = ViewportService の sessionId(1..3)。Row/Column = 2x2 の定位置。
                new(this.FindControl<SceneViewportPaneView>("PaneTopRightView"), 1, 0, 2),
                new(this.FindControl<SceneViewportPaneView>("PaneBottomLeftView"), 2, 2, 0),
                new(this.FindControl<SceneViewportPaneView>("PaneBottomRightView"), 3, 2, 2),
            };
            // ドロップ成立時とピック時に Focus() で受け取れるように(既定の UserControl はフォーカス不可)。
            Focusable = true;
            // 入力スコープ名。埋め込みネイティブ窓をクリックしても Avalonia のフォーカスは動かないので、
            // ピック経路(SelectionSyncContribution)がここへフォーカスを寄せる。名前を付けておくことで
            // 「focusedPanel が空」という不在条件に頼らず、ビューポート向けの割り当てを宣言で書ける。
            ZenEditor.UI.InputScope.SetName(this, ViewportScopeName);
            DataContextChanged += (_, _) =>
            {
                if (_viewModel != null)
                {
                    _viewModel.PropertyChanged -= OnViewModelPropertyChanged;
                }
                _viewModel = DataContext as ViewportViewModel;
                if (_viewModel != null)
                {
                    _viewModel.AttachHost(this.FindControl<NativeAppHost>("Host")!);
                    _viewModel.PropertyChanged += OnViewModelPropertyChanged;
                    UpdatePaneLayout();
                }
            };
            // アセットドロップ(コンテンツブラウザ → ビューポート = シーンへ実体化)。
            // 注意: ランタイム接続後は埋め込みネイティブ窓(子 HWND)が領域を覆い、OLE ドラッグは
            // その HWND に吸われて Avalonia の DragOver/Drop は届かない。そのためアプリ内ドラッグ中
            // だけ透明なドロップオーバーレイ窓を上に重ねる(下の OnAssetDragStarted)。
            // この直付けハンドラはプレースホルダ表示中(未接続)の保険として残す。
            AddHandler(DragDrop.DragOverEvent, OnAssetDragOver);
            AddHandler(DragDrop.DropEvent, OnAssetDrop);
            AttachedToVisualTree += (_, _) =>
            {
                Core.Services.AssetDragPayload.DragStarted += OnAssetDragStarted;
                Core.Services.AssetDragPayload.DragEnded += OnAssetDragEnded;
            };
            DetachedFromVisualTree += (_, _) =>
            {
                Core.Services.AssetDragPayload.DragStarted -= OnAssetDragStarted;
                Core.Services.AssetDragPayload.DragEnded -= OnAssetDragEnded;
                CloseDropOverlay();
            };
        }

        private ViewportViewModel? _viewModel;

        // ペインレイアウトの対象(XAML ロード時に 1 回だけ解決)。
        private readonly Panel? _mainPaneCell;
        private readonly GridSplitter? _splitterVertical;
        private readonly GridSplitter? _splitterHorizontal;
        private readonly PaneCell[] _paneCells;

        /// <summary>追加ペイン 1 枚のレイアウト情報(PaneIndex = sessionId、Row/Column = 2x2 の定位置)。</summary>
        private readonly record struct PaneCell(SceneViewportPaneView? View, int PaneIndex, int Row, int Column);

        private void OnViewModelPropertyChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
        {
            if ((e.PropertyName == nameof(ViewportViewModel.IsViewportSplit)
                    || e.PropertyName == nameof(ViewportViewModel.MaximizedPaneIndex)) && _viewModel != null)
            {
                UpdatePaneLayout();
            }
        }

        /// <summary>
        /// ペインレイアウトの切替(単面 / 2x2 / 最大化)。メインペインのスパン・追加ペインの位置と
        /// 可視・スプリッタの可視を切り替えるだけ(埋め込み窓の開閉はサービスが IPC で行う)。
        /// </summary>
        private void UpdatePaneLayout()
        {
            bool split = _viewModel?.IsViewportSplit ?? false;
            int maximized = split ? (_viewModel?.MaximizedPaneIndex ?? -1) : -1;
            bool grid2x2 = split && maximized == -1;

            // メインペイン: 単面/メイン最大化=全面、2x2=左上、追加ペイン最大化=非表示。
            if (_mainPaneCell != null)
            {
                bool mainFull = !split || maximized == 0;
                Grid.SetRowSpan(_mainPaneCell, mainFull ? 3 : 1);
                Grid.SetColumnSpan(_mainPaneCell, mainFull ? 3 : 1);
                _mainPaneCell.IsVisible = !split || maximized <= 0;
            }

            // スプリッタは 2x2(最大化なし)のときだけ。
            if (_splitterVertical != null)
            {
                _splitterVertical.IsVisible = grid2x2;
            }
            if (_splitterHorizontal != null)
            {
                _splitterHorizontal.IsVisible = grid2x2;
            }

            // 追加ペイン: 2x2 の定位置(Row/Column)/ 最大化中は全面(0,0 スパン 3x3)へ移す。
            foreach (PaneCell cell in _paneCells)
            {
                if (cell.View is not { } pane)
                {
                    continue;
                }
                bool paneMaximized = maximized == cell.PaneIndex;
                pane.IsVisible = grid2x2 || paneMaximized;
                Grid.SetRow(pane, paneMaximized ? 0 : cell.Row);
                Grid.SetColumn(pane, paneMaximized ? 0 : cell.Column);
                Grid.SetRowSpan(pane, paneMaximized ? 3 : 1);
                Grid.SetColumnSpan(pane, paneMaximized ? 3 : 1);
            }
        }

        /// <summary>
        /// 表示フラグのドロップダウン: 右クリックメニューと同じ共通メニューで開く(カテゴリ = 見出し・チェックは
        /// 押しても閉じない・項目が多ければ検索欄)。項目は VM(<see cref="ViewportViewModel.BuildShowFlagItems"/>)が組む = ここは配線のみ。
        /// 開くたびに組み直す = チェック表示は常に最新。
        /// </summary>
        private void OnShowFlagsClick(object? sender, Avalonia.Interactivity.RoutedEventArgs e)
        {
            if (DataContext is not ViewportViewModel vm || sender is not Control button)
            {
                return;
            }
            var menu = new ContextMenu
            {
                ItemsSource = AvaloniaMenuFactory.BuildItemsWithSearch(CheckMenuNodes.FromItems(vm.BuildShowFlagItems())),
                Placement = PlacementMode.BottomEdgeAlignedLeft,
                PlacementTarget = button,
            };
            menu.Open(button);
        }

        // ===== ドラッグ中ドロップオーバーレイ(ネイティブ埋め込み窓の airspace 回避)=====

        private Window? _dropOverlay;

        private void OnAssetDragStarted(string payload)
        {
            if (_dropOverlay != null
                || DataContext is not ViewportViewModel vm
                || !vm.CanDropAssets(payload)
                || TopLevel.GetTopLevel(this) is not Window owner)
            {
                return;
            }
            var host = this.FindControl<NativeAppHost>("Host");
            if (host == null || !host.IsVisible || host.Bounds.Width <= 0 || host.Bounds.Height <= 0)
            {
                return;
            }

            PixelPoint origin = host.PointToScreen(new Point(0, 0));
            _dropOverlay = new Window
            {
                SystemDecorations = SystemDecorations.None,
                ShowInTaskbar = false,
                ShowActivated = false, // ドラッグ中にフォーカスを奪わない
                CanResize = false,
                Focusable = false,
                TransparencyLevelHint = new[] { WindowTransparencyLevel.Transparent },
                // 視覚は完全に出さない(ゴースト表示はランタイム側の配置プレビューが担う)。
                // ただし alpha=0 だと Windows がクリック透過にするため、非ゼロ最小 alpha で
                // ヒットテスト(OLE ドロップ)だけ成立させる。
                Background = new SolidColorBrush(Color.FromArgb(1, 0, 0, 0)),
                Position = origin,
                Width = host.Bounds.Width,
                Height = host.Bounds.Height,
                DataContext = DataContext,
            };
            DragDrop.SetAllowDrop(_dropOverlay, true);
            _dropOverlay.AddHandler(DragDrop.DragOverEvent, OnAssetDragOver);
            _dropOverlay.AddHandler(DragDrop.DropEvent, OnAssetDrop);
            _dropOverlay.Show(owner);
        }

        private void OnAssetDragEnded()
        {
            (DataContext as ViewportViewModel)?.EndAssetDrag();
            CloseDropOverlay();
        }

        private void CloseDropOverlay()
        {
            _dropOverlay?.Close();
            _dropOverlay = null;
        }

        private void OnAssetDragOver(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(ZenEditor.Core.Services.AssetDragPayload.Format))
            {
                return;
            }
            string? payload = e.Data.Get(ZenEditor.Core.Services.AssetDragPayload.Format) as string;
            bool ok = DataContext is ViewportViewModel vm && vm.CanDropAssets(payload);
            // 受理時は入ってくる値(=ドラッグ源の許可集合)を保つ。上書きすると許可外=×になる。
            e.DragEffects = ok ? e.DragEffects : DragDropEffects.None;
            e.Handled = true;

            // オーバーレイ上のカーソル位置で、ランタイムの配置プレビュー(ゴースト+レイ配置)を駆動する。
            if (ok && _dropOverlay is { } overlay
                && overlay.ClientSize.Width > 0 && overlay.ClientSize.Height > 0)
            {
                Point position = e.GetPosition(overlay);
                ((ViewportViewModel)DataContext!).UpdateAssetDrag(
                    payload,
                    position.X / overlay.ClientSize.Width,
                    position.Y / overlay.ClientSize.Height);
            }
        }

        private void OnAssetDrop(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(ZenEditor.Core.Services.AssetDragPayload.Format))
            {
                return;
            }
            e.Handled = true;
            string? payload = e.Data.Get(ZenEditor.Core.Services.AssetDragPayload.Format) as string;
            if ((DataContext as ViewportViewModel)?.DropAssets(payload) == true)
            {
                // 配置成立 → 作業対象は生成エンティティ(モデル選択)へ移る。フォーカスもここへ移して
                // focusedPanel をドラッグ元(ContentBrowser)から抜く。残したままだと Delete が
                // ContentBrowser.Delete に勝たれて(CB 選択は空= CanExecute 偽)握りつぶされ、
                // グローバルの Scene.DeleteSelection(focusedPanel 空が条件)が効かない。
                Focus();
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
