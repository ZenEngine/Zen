using System.Collections.ObjectModel;
using System.ComponentModel;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.VisualTree;

namespace ZenEditor.UI
{
    /// <summary>
    /// タブストリップ+メニュー行+コンテンツを持つタブホスト。<see cref="EditorTabWindow"/>(タブ専用窓)と
    /// メインウィンドウ(常設のレベルタブ+ドッキングされたアセットタブ)の両方がこれを埋め込む。
    /// タブは 1) ドラッグで並べ替え 2) 垂直に引きはがして別窓化 3) 他ホストのタブストリップへ
    /// ドロップして合流 できる(合流先には挿入位置プレビューを表示)。
    /// 各タブのコンテンツは <c>IsVisible</c> 切替で保持する(埋め込み HWND のコンテナを壊さない)。
    /// </summary>
    public partial class EditorTabHostPanel : UserControl
    {
        // MRU 順(先頭=最後にアクティブ化されたホスト窓のパネル)。新規タブの追加先とドロップ判定に使う。
        private static readonly List<EditorTabHostPanel> _hosts = new();
        private static readonly ReadOnlyCollection<EditorTabHostPanel> _readOnlyHosts = _hosts.AsReadOnly();

        /// <summary>表示中のタブホスト(最後にアクティブ化した順)。</summary>
        public static IReadOnlyList<EditorTabHostPanel> Hosts => _readOnlyHosts;

        /// <summary>常設タブのコンテンツ(メインウィンドウのレベルエディタ等)。設定すると先頭タブになる。</summary>
        public static readonly StyledProperty<Control?> PermanentContentProperty =
            AvaloniaProperty.Register<EditorTabHostPanel, Control?>(nameof(PermanentContent));

        /// <summary>常設タブの見出し。</summary>
        public static readonly StyledProperty<string> PermanentTabTitleProperty =
            AvaloniaProperty.Register<EditorTabHostPanel, string>(nameof(PermanentTabTitle), "Level");

        public static readonly StyledProperty<IImage?> PermanentTabIconProperty =
            AvaloniaProperty.Register<EditorTabHostPanel, IImage?>(nameof(PermanentTabIcon));

        /// <summary>常設タブの未保存状態(見出し横の「*」)。</summary>
        public static readonly StyledProperty<bool> PermanentTabIsDirtyProperty =
            AvaloniaProperty.Register<EditorTabHostPanel, bool>(nameof(PermanentTabIsDirty));

        /// <summary>タブストリップ右端に置く追加コンテンツ(タブ窓のキャプションボタン等)。</summary>
        public static readonly StyledProperty<Control?> TrailingContentProperty =
            AvaloniaProperty.Register<EditorTabHostPanel, Control?>(nameof(TrailingContent));

        /// <summary>
        /// アクティブタブのメニューをストリップ直下の行に出すか。メインウィンドウは false にして
        /// タイトルバーのメニューへ差し替える(<see cref="ChromeChanged"/> を購読して自前で表示)。
        /// </summary>
        public static readonly StyledProperty<bool> ShowMenuRowProperty =
            AvaloniaProperty.Register<EditorTabHostPanel, bool>(nameof(ShowMenuRow), true);

        public bool ShowMenuRow
        {
            get => GetValue(ShowMenuRowProperty);
            set => SetValue(ShowMenuRowProperty, value);
        }

        public Control? PermanentContent
        {
            get => GetValue(PermanentContentProperty);
            set => SetValue(PermanentContentProperty, value);
        }

        public string PermanentTabTitle
        {
            get => GetValue(PermanentTabTitleProperty);
            set => SetValue(PermanentTabTitleProperty, value);
        }

        public bool PermanentTabIsDirty
        {
            get => GetValue(PermanentTabIsDirtyProperty);
            set => SetValue(PermanentTabIsDirtyProperty, value);
        }

        public IImage? PermanentTabIcon
        {
            get => GetValue(PermanentTabIconProperty);
            set => SetValue(PermanentTabIconProperty, value);
        }

        public Control? TrailingContent
        {
            get => GetValue(TrailingContentProperty);
            set => SetValue(TrailingContentProperty, value);
        }

        public ObservableCollection<EditorTab> Tabs { get; } = new();

        public EditorTab? ActiveTab { get; private set; }

        /// <summary>このパネルを載せている窓(未接続なら null)。</summary>
        public Window? HostWindow => VisualRoot as Window;

        /// <summary>タブが空になった(タブ専用窓は自分を閉じる)。常設タブがあるホストでは発火しない。</summary>
        public event Action? Emptied;

        /// <summary>アクティブタブまたはそのタイトル/メニューが変わった(窓タイトル同期用)。</summary>
        public event Action? ChromeChanged;

        /// <summary>タブ外の空き領域が押された(タブ窓はタイトルバードラッグ=窓移動に使う)。</summary>
        public event Action<PointerPressedEventArgs>? EmptyAreaPointerPressed;

        /// <summary>タブ外の空き領域がダブルタップされた(タブ窓は最大化トグルに使う)。</summary>
        public event Action? EmptyAreaDoubleTapped;

        // ---- タブドラッグ状態 ----
        private EditorTab? _dragTab;
        private Point _dragPressPos;              // このパネルのローカル座標
        private bool _dragging;
        private IPointer? _dragPointer;
        private IDisposable? _dragChromeSuppression; // ドラッグ中はタイトルバー行を隠す(タブを掴んでいる見た目)
        private EditorTabWindow? _dragWindow;     // 窓ごと移動モードの対象(分離した新窓 or 自窓)
        private EditorTabHostPanel? _dropTarget;  // 挿入プレビュー表示中の合流候補
        private bool _permanentTabCreated;
        private const double DragThreshold = 4.0;  // ドラッグ開始とみなす移動量
        private const double TearOffSlack = 16.0;  // タブ列からこの距離だけ縦に外れたら分離
        private static readonly PixelPoint GrabOffset = new(100, 20); // 分離窓のつかみ位置

        public EditorTabHostPanel()
        {
            InitializeComponent();
            TabStrip.ItemsSource = Tabs;

            StripArea.PointerPressed += OnStripPointerPressed;
            StripArea.PointerMoved += OnStripPointerMoved;
            StripArea.PointerReleased += OnStripPointerReleased;
            StripArea.PointerCaptureLost += OnStripPointerCaptureLost;
            StripArea.DoubleTapped += OnStripDoubleTapped;
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == TrailingContentProperty)
            {
                TrailingHost.Content = TrailingContent;
            }
            else if (change.Property == ShowMenuRowProperty)
            {
                RefreshChrome();
            }
            else if ((change.Property == PermanentTabTitleProperty || change.Property == PermanentTabIsDirtyProperty
                || change.Property == PermanentTabIconProperty)
                && _permanentTabCreated)
            {
                // 常設タブの見出し/未保存印はホスト側の状態(アクティブなレベル名・dirty)に追従する。
                foreach (EditorTab tab in Tabs)
                {
                    if (tab.IsPermanent)
                    {
                        tab.Title = PermanentTabTitle;
                        tab.Icon = PermanentTabIcon;
                        tab.IsDirty = PermanentTabIsDirty;
                    }
                }
            }
            else if (change.Property == PermanentContentProperty && !_permanentTabCreated
                && PermanentContent is { } permanent)
            {
                _permanentTabCreated = true;
                AddTab(new EditorTab
                {
                    Title = PermanentTabTitle,
                    Icon = PermanentTabIcon,
                    IsDirty = PermanentTabIsDirty,
                    Content = permanent,
                    IsPermanent = true,
                }, index: 0);
            }
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (!_hosts.Contains(this))
            {
                _hosts.Insert(0, this);
            }
            if (VisualRoot is Window window)
            {
                window.Activated += OnHostWindowActivated;
            }
        }

        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
            ResetDragState(releasePointerCapture: true);
            base.OnDetachedFromVisualTree(e);
            _hosts.Remove(this);
            if (e.Root is Window window)
            {
                window.Activated -= OnHostWindowActivated;
            }
        }

        private void OnHostWindowActivated(object? sender, EventArgs e)
        {
            _hosts.Remove(this);
            _hosts.Insert(0, this); // MRU 先頭へ
        }

        /// <summary>最後にアクティブだった表示中ホスト(新規タブの既定の追加先)。</summary>
        public static EditorTabHostPanel? MostRecentVisible() =>
            _hosts.FirstOrDefault(h => h.IsVisible && h.VisualRoot is Window { IsVisible: true });

        // ===== タブ管理 =====

        /// <summary>タブを末尾(または index)へ追加する。activate 指定でアクティブ化。</summary>
        public void AddTab(EditorTab tab, int index = -1, bool activate = true)
        {
            if (tab.IsClosed)
            {
                throw new InvalidOperationException("A closed tab cannot be added to a host.");
            }
            if (tab.Host != null)
            {
                throw new InvalidOperationException(
                    "A tab must be detached from its current host before it can be added to another host.");
            }
            tab.Host = this;
            tab.Content.IsVisible = false;
            if (!ContentHost.Children.Contains(tab.Content))
            {
                ContentHost.Children.Add(tab.Content);
            }
            if (index < 0 || index > Tabs.Count)
            {
                index = Tabs.Count;
            }
            Tabs.Insert(index, tab);
            if (activate || Tabs.Count == 1)
            {
                ActivateTab(tab);
            }
        }

        /// <summary>タブをアクティブにする(コンテンツ表示・メニュー・窓タイトルを切り替え)。</summary>
        public void ActivateTab(EditorTab tab, bool activateWindow = false)
        {
            if (!Tabs.Contains(tab))
            {
                return;
            }
            if (ActiveTab != tab)
            {
                if (ActiveTab is { } prev)
                {
                    prev.IsActive = false;
                    prev.Content.IsVisible = false;
                    prev.PropertyChanged -= OnActiveTabPropertyChanged;
                }
                ActiveTab = tab;
                tab.IsActive = true;
                tab.Content.IsVisible = true;
                tab.PropertyChanged += OnActiveTabPropertyChanged;
                RefreshChrome();
            }
            if (activateWindow && VisualRoot is Window window)
            {
                window.Activate();
            }
        }

        /// <summary>タブを閉じる(Closed を発火)。常設タブは閉じない。</summary>
        public void CloseTab(EditorTab tab)
        {
            if (tab.IsPermanent || !Tabs.Contains(tab))
            {
                return;
            }
            DetachTab(tab);
            tab.RaiseClosed();
        }

        /// <summary>
        /// タブをこのホストから外す(Closed は発火しない=移設用)。空になったら <see cref="Emptied"/>。
        /// </summary>
        public void DetachTab(EditorTab tab)
        {
            int index = Tabs.IndexOf(tab);
            if (index < 0)
            {
                return;
            }
            Tabs.RemoveAt(index);
            ContentHost.Children.Remove(tab.Content);
            tab.Host = null;
            if (ActiveTab == tab)
            {
                tab.IsActive = false;
                tab.PropertyChanged -= OnActiveTabPropertyChanged;
                ActiveTab = null;
                if (Tabs.Count > 0)
                {
                    ActivateTab(Tabs[Math.Min(index, Tabs.Count - 1)]);
                }
                else
                {
                    RefreshChrome();
                }
            }
            if (Tabs.Count == 0)
            {
                Emptied?.Invoke();
            }
        }

        /// <summary>全タブを外して Closed を発火する(ホスト窓のクローズ時)。常設タブも対象。</summary>
        public void CloseAllTabs()
        {
            var remaining = Tabs.ToList();
            if (ActiveTab is { } active)
            {
                active.PropertyChanged -= OnActiveTabPropertyChanged;
            }
            ActiveTab = null;
            Tabs.Clear();
            ContentHost.Children.Clear();
            foreach (EditorTab tab in remaining)
            {
                tab.IsActive = false;
                tab.Content.IsVisible = false;
                tab.Host = null;
                tab.RaiseClosed();
            }
            RefreshChrome();
        }

        // ===== メニュー / タイトル追従 =====

        private void OnActiveTabPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName is nameof(EditorTab.Title) or nameof(EditorTab.MenuItems))
            {
                RefreshChrome();
            }
        }

        private void RefreshChrome()
        {
            // メニュー行を使わないホスト(メインウィンドウ)では項目を握らない
            // (タイトルバー側メニューへ同じコントロール群を渡すため、二重親を避ける)。
            TabMenu.ItemsSource = ShowMenuRow ? ActiveTab?.MenuItems : null;
            TabMenu.IsVisible = ShowMenuRow && ActiveTab?.MenuItems != null;
            ChromeChanged?.Invoke();
        }

        // ===== タブ操作(クリック / ドラッグ / 分離 / 合流)=====

        private void OnTabCloseClick(object? sender, RoutedEventArgs e)
        {
            if ((sender as Control)?.DataContext is EditorTab tab)
            {
                CloseTab(tab);
                e.Handled = true;
            }
        }

        private void OnStripPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            EditorTab? tab = TabFromSource(e.Source);
            PointerPoint point = e.GetCurrentPoint(this);

            if (tab != null && point.Properties.IsMiddleButtonPressed)
            {
                CloseTab(tab); // 中クリックで閉じる(ブラウザ同様)。常設タブは CloseTab 側で無視
                e.Handled = true;
                return;
            }
            if (!point.Properties.IsLeftButtonPressed || IsFromButton(e.Source))
            {
                return;
            }
            if (tab == null)
            {
                EmptyAreaPointerPressed?.Invoke(e); // タブ窓: タイトルバードラッグ=窓移動
                return;
            }
            ActivateTab(tab, activateWindow: true);
            if (tab.IsPermanent)
            {
                return; // 常設タブは分離/並べ替え対象外
            }
            _dragTab = tab;
            _dragPressPos = e.GetPosition(this);
            _dragging = false;
            _dragPointer = e.Pointer;
            _dragWindow = null;
            e.Pointer.Capture(StripArea); // タブ分離後もこのパネルでムーブを受け続ける
            e.Handled = true;
        }

        private void OnStripPointerMoved(object? sender, PointerEventArgs e)
        {
            if (_dragTab == null)
            {
                return;
            }
            Point pos = e.GetPosition(this);
            if (!_dragging)
            {
                if (Math.Abs(pos.X - _dragPressPos.X) < DragThreshold
                    && Math.Abs(pos.Y - _dragPressPos.Y) < DragThreshold)
                {
                    return;
                }
                _dragging = true;
            }

            if (_dragWindow != null)
            {
                // 窓ごと移動モード: 分離済みの窓(または単一タブの自窓)をポインタへ追従させ、
                // 合流候補のストリップ上では挿入位置プレビューを出す(候補が透けるよう窓を半透明に)。
                PixelPoint screen = this.PointToScreen(pos);
                _dragWindow.Position = new PixelPoint(screen.X - GrabOffset.X, screen.Y - GrabOffset.Y);
                UpdateDropPreview(screen);
                return;
            }

            Rect stripArea = StripArea.Bounds; // パネル座標(ストリップは最上段)
            if (pos.Y >= stripArea.Top - TearOffSlack && pos.Y <= stripArea.Bottom + TearOffSlack)
            {
                ReorderTo(pos);
                return;
            }

            // タブ列から縦に外れた: 分離(タブ窓の単一タブなら窓ごと移動に切り替え)。
            if (Tabs.Count == 1 && VisualRoot is EditorTabWindow selfWindow)
            {
                _dragWindow = selfWindow;
            }
            else
            {
                EditorTab tab = _dragTab;
                var torn = new EditorTabWindow();
                if (VisualRoot is Window sourceWindow)
                {
                    // 元窓よりひと回り小さく開く(最大化窓から切り離したとき、同サイズの
                    // フルスクリーン級が 2 枚並ぶのは大きすぎる)。ClientSize は最大化中も実寸。
                    torn.Width = Math.Max(640, sourceWindow.ClientSize.Width * 0.8);
                    torn.Height = Math.Max(420, sourceWindow.ClientSize.Height * 0.8);
                }
                DetachTab(tab);
                torn.Panel.AddTab(tab);
                // クローム抑制は Show より前に行う(タイトルバーが一瞬見えるチラつきを避ける)。
                _dragChromeSuppression = torn.SuppressChromeForTabDrag();
                PixelPoint screen = this.PointToScreen(pos);
                torn.Position = new PixelPoint(screen.X - GrabOffset.X, screen.Y - GrabOffset.Y);
                torn.Show();
                torn.Activate();
                _dragWindow = torn;
            }
            _dragChromeSuppression ??= _dragWindow.SuppressChromeForTabDrag();
        }

        private void OnStripPointerReleased(object? sender, PointerReleasedEventArgs e)
        {
            EditorTab? tab = _dragTab;
            EditorTabWindow? dragged = _dragWindow;
            PixelPoint screen = this.PointToScreen(e.GetPosition(this));
            ResetDragState(releasePointerCapture: true);

            // 窓ごと移動モードで離した: 合流候補のストリップ上なら移設。
            if (tab != null && dragged != null)
            {
                if (FindDropTarget(screen, dragged) is { } target)
                {
                    int index = target.InsertionIndexAtScreen(screen);
                    dragged.Panel.DetachTab(tab); // 空になった窓は Emptied → 自動クローズ
                    target.AddTab(tab, index);
                    target.ActivateTab(tab, activateWindow: true);
                }
            }
        }

        private void OnStripPointerCaptureLost(object? sender, PointerCaptureLostEventArgs e) =>
            ResetDragState(releasePointerCapture: false);

        private void ResetDragState(bool releasePointerCapture)
        {
            IPointer? pointer = _dragPointer;
            EditorTabWindow? dragged = _dragWindow;

            _dragTab = null;
            _dragWindow = null;
            _dragPointer = null;
            _dragging = false;

            ClearDropPreview(restoreOpacity: dragged);
            _dragChromeSuppression?.Dispose();
            _dragChromeSuppression = null;

            if (releasePointerCapture)
            {
                pointer?.Capture(null);
            }
        }

        private void OnStripDoubleTapped(object? sender, TappedEventArgs e)
        {
            if (TabFromSource(e.Source) == null && !IsFromButton(e.Source))
            {
                EmptyAreaDoubleTapped?.Invoke();
            }
        }

        /// <summary>ドラッグ中のタブをポインタ X 位置に応じて並べ替える(常設タブより左へは入れない)。</summary>
        private void ReorderTo(Point pos)
        {
            if (_dragTab == null)
            {
                return;
            }
            int current = Tabs.IndexOf(_dragTab);
            int target = InsertionIndexAtScreen(this.PointToScreen(pos), exclude: _dragTab);
            if (target > current)
            {
                target--; // 自分を除いた挿入位置 → 移動後 index
            }
            int firstMovable = Tabs.TakeWhile(t => t.IsPermanent).Count();
            target = Math.Clamp(target, firstMovable, Tabs.Count - 1);
            if (target != current && current >= 0)
            {
                Tabs.Move(current, target);
            }
        }

        // ===== 合流(ドロップ)判定と挿入プレビュー =====

        /// <summary>スクリーン座標がストリップ上にある合流候補ホストを探す(ドラッグ中の窓のパネルは除く)。</summary>
        private static EditorTabHostPanel? FindDropTarget(PixelPoint screen, EditorTabWindow dragged)
        {
            foreach (EditorTabHostPanel candidate in _hosts.ToList())
            {
                if (candidate.VisualRoot is not Window window || window == dragged
                    || !window.IsVisible || window.WindowState == WindowState.Minimized)
                {
                    continue;
                }
                if (ScreenRectOf(candidate.StripArea).Contains(screen))
                {
                    return candidate;
                }
            }
            return null;
        }

        // ドラッグ位置の合流候補に挿入プレビューを出し、離脱したら消す。候補が下に透けるよう
        // ドラッグ中の窓は半透明化する(プレビュー棒は候補ストリップ側に出るため)。
        private void UpdateDropPreview(PixelPoint screen)
        {
            EditorTabHostPanel? target = _dragWindow != null ? FindDropTarget(screen, _dragWindow) : null;
            if (_dropTarget != target)
            {
                _dropTarget?.HideDropIndicator();
                _dropTarget = target;
            }
            if (target != null)
            {
                target.ShowDropIndicatorAt(target.InsertionIndexAtScreen(screen));
                if (_dragWindow != null)
                {
                    _dragWindow.Opacity = 0.4;
                }
            }
            else if (_dragWindow != null)
            {
                _dragWindow.Opacity = 1.0;
            }
        }

        private void ClearDropPreview(EditorTabWindow? restoreOpacity)
        {
            _dropTarget?.HideDropIndicator();
            _dropTarget = null;
            if (restoreOpacity != null)
            {
                restoreOpacity.Opacity = 1.0;
            }
        }

        /// <summary>挿入位置プレビュー(縦棒)を index のタブ境界に表示する。</summary>
        public void ShowDropIndicatorAt(int index)
        {
            double x = 8; // タブが無いときのストリップ左端
            if (Tabs.Count > 0)
            {
                int clamped = Math.Clamp(index, 0, Tabs.Count);
                Control? container = clamped < Tabs.Count
                    ? TabStrip.ContainerFromIndex(clamped)
                    : TabStrip.ContainerFromIndex(Tabs.Count - 1);
                if (container == null)
                {
                    return;
                }
                Point anchor = clamped < Tabs.Count
                    ? new Point(0, 0)
                    : new Point(container.Bounds.Width, 0);
                x = container.TranslatePoint(anchor, StripLayer)?.X ?? x;
            }
            Canvas.SetLeft(DropIndicator, x - 1.5);
            Canvas.SetTop(DropIndicator, StripArea.Bounds.Height - 31); // タブ(34px)の縦中心に合わせる
            DropIndicator.IsVisible = true;
        }

        public void HideDropIndicator() => DropIndicator.IsVisible = false;

        /// <summary>スクリーン X 位置から、タブ列内の挿入先 index を求める(各タブの中心と比較)。</summary>
        public int InsertionIndexAtScreen(PixelPoint screen) => InsertionIndexAtScreen(screen, exclude: null);

        private int InsertionIndexAtScreen(PixelPoint screen, EditorTab? exclude)
        {
            int index = 0;
            for (int i = 0; i < Tabs.Count; i++)
            {
                if (Tabs[i] == exclude)
                {
                    continue;
                }
                if (TabStrip.ContainerFromIndex(i) is not { } container)
                {
                    continue;
                }
                PixelPoint center = container.PointToScreen(
                    new Point(container.Bounds.Width / 2, container.Bounds.Height / 2));
                if (screen.X > center.X)
                {
                    index++;
                }
            }
            return index;
        }

        private static PixelRect ScreenRectOf(Control control)
        {
            PixelPoint topLeft = control.PointToScreen(new Point(0, 0));
            PixelPoint bottomRight = control.PointToScreen(
                new Point(control.Bounds.Width, control.Bounds.Height));
            return new PixelRect(topLeft,
                new PixelSize(bottomRight.X - topLeft.X, bottomRight.Y - topLeft.Y));
        }

        private EditorTab? TabFromSource(object? source)
        {
            for (Visual? v = source as Visual; v != null && v != StripArea; v = v.GetVisualParent())
            {
                if (v is Control { DataContext: EditorTab tab } && Tabs.Contains(tab))
                {
                    return tab;
                }
            }
            return null;
        }

        private static bool IsFromButton(object? source)
        {
            for (Visual? v = source as Visual; v != null; v = v.GetVisualParent())
            {
                if (v is Button)
                {
                    return true;
                }
            }
            return false;
        }
    }
}
