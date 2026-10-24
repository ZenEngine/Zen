using System.Collections;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.VisualTree;

namespace ZenEditor.UI
{
    /// <summary>
    /// エディタ共通のタイトルバー(タイトル文字 + メニュー + 自前キャプションボタン)。
    /// <c>ExtendClientAreaToDecorationsHint</c> で OS のタイトルバーを消した窓の最上段に置く。
    /// ドラッグ移動 / ダブルクリック最大化 / 最小化・最大化・閉じるを内蔵し、
    /// タイトル文字はホスト <see cref="Window.Title"/> に自動追従する。
    /// メニュー内容は <see cref="MenuItemsSource"/> バインド、または <see cref="Menu"/> へ直接設定する。
    /// 窓全体をこの形式に包むヘルパは <see cref="EditorWindowChrome"/>。
    /// </summary>
    public partial class EditorTitleBar : UserControl
    {
        /// <summary>メニューバー項目(AvaloniaMenuFactory.BuildItems の結果等)。null/空なら何も出ない。</summary>
        public static readonly StyledProperty<IEnumerable?> MenuItemsSourceProperty =
            AvaloniaProperty.Register<EditorTitleBar, IEnumerable?>(nameof(MenuItemsSource));

        public IEnumerable? MenuItemsSource
        {
            get => GetValue(MenuItemsSourceProperty);
            set => SetValue(MenuItemsSourceProperty, value);
        }

        /// <summary>
        /// キャプションボタンの左に置く任意の内容(開いているプロジェクト名など、情報表示向け)。
        /// ツールチップが要るので既定でヒット可能だが、自前の pointer ハンドラを持たなければ
        /// バー側のドラッグ移動(<see cref="OnBarPointerPressed"/>)はそのまま効く。
        /// </summary>
        public static readonly StyledProperty<object?> RightContentProperty =
            AvaloniaProperty.Register<EditorTitleBar, object?>(nameof(RightContent));

        public object? RightContent
        {
            get => GetValue(RightContentProperty);
            set => SetValue(RightContentProperty, value);
        }

        /// <summary>メニュー本体(MainWindow のように ItemsSource を直接組む窓向け)。</summary>
        public Menu Menu => MenuHost;

        private Window? _window;
        private int _menuSuppressionCount;
        private bool _menuVisibilityBeforeSuppression;

        public EditorTitleBar()
        {
            InitializeComponent();

            MinimizeButton.Click += (_, _) => SetWindowState(WindowState.Minimized);
            MaximizeButton.Click += (_, _) => ToggleMaximize();
            CloseButton.Click += (_, _) => _window?.Close();

            // タイトルバー領域でウィンドウをドラッグ移動 / ダブルクリックで最大化。
            PointerPressed += OnBarPointerPressed;
            DoubleTapped += OnBarDoubleTapped;
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == MenuItemsSourceProperty)
            {
                MenuHost.ItemsSource = MenuItemsSource;
            }
            else if (change.Property == RightContentProperty)
            {
                RightHost.Content = RightContent;
                RightHost.IsVisible = RightContent != null;
            }
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            _window = VisualRoot as Window; // ヘッドレステスト等、窓外なら無効(ボタンは no-op)
            if (_window != null)
            {
                _window.PropertyChanged += OnWindowPropertyChanged;
                TitleText.Text = _window.Title;
                UpdateMaximizeGlyph();
            }
        }

        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnDetachedFromVisualTree(e);
            if (_window != null)
            {
                _window.PropertyChanged -= OnWindowPropertyChanged;
                _window = null;
            }
        }

        private void OnWindowPropertyChanged(object? sender, AvaloniaPropertyChangedEventArgs e)
        {
            if (e.Property == Window.TitleProperty)
            {
                TitleText.Text = _window?.Title;
            }
            else if (e.Property == Window.WindowStateProperty)
            {
                UpdateMaximizeGlyph();
            }
        }

        // 最大化中は「元に戻す」グリフへ切り替える。
        private void UpdateMaximizeGlyph() =>
            MaximizeButton.Content = _window?.WindowState == WindowState.Maximized ? "" : "";

        private void SetWindowState(WindowState state)
        {
            if (_window != null)
            {
                _window.WindowState = state;
            }
        }

        private void ToggleMaximize()
        {
            if (_window != null)
            {
                _window.WindowState = _window.WindowState == WindowState.Maximized
                    ? WindowState.Normal
                    : WindowState.Maximized;
            }
        }

        private void OnBarPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            // メニュー・ボタン上は除外し、タイトル文字や空き領域を掴んだときだけ移動。
            if (_window != null && !IsFromMenuOrButton(e.Source)
                && e.GetCurrentPoint(_window).Properties.IsLeftButtonPressed)
            {
                using IDisposable suppression = SuppressMenu();
                _window.BeginMoveDrag(e);
            }
        }

        /// <summary>
        /// メニューを一時的に隠す。返されたスコープを破棄すると直前の表示状態へ戻る。
        /// ネスト可能で、最も外側のスコープが終了するまで非表示を維持する。
        /// </summary>
        public IDisposable SuppressMenu()
        {
            if (_menuSuppressionCount++ == 0)
            {
                _menuVisibilityBeforeSuppression = MenuHost.IsVisible;
                MenuHost.IsVisible = false;
            }
            return new MenuSuppression(this);
        }

        private void ReleaseMenuSuppression()
        {
            if (_menuSuppressionCount == 0 || --_menuSuppressionCount != 0)
            {
                return;
            }
            MenuHost.IsVisible = _menuVisibilityBeforeSuppression;
        }

        private sealed class MenuSuppression(EditorTitleBar owner) : IDisposable
        {
            private EditorTitleBar? _owner = owner;

            public void Dispose()
            {
                EditorTitleBar? current = Interlocked.Exchange(ref _owner, null);
                current?.ReleaseMenuSuppression();
            }
        }

        private void OnBarDoubleTapped(object? sender, TappedEventArgs e)
        {
            // MenuItem のヘッダーは TextBlock なので、メニュー/ボタン由来は最大化トグルしない。
            if (!IsFromMenuOrButton(e.Source))
            {
                ToggleMaximize();
            }
        }

        /// <summary>イベント発生元が Menu / MenuItem / Button の配下かどうか。</summary>
        private static bool IsFromMenuOrButton(object? source)
        {
            for (Visual? v = source as Visual; v != null; v = v.GetVisualParent())
            {
                if (v is MenuItem or Avalonia.Controls.Menu or Button)
                {
                    return true;
                }
            }
            return false;
        }
    }

    /// <summary>
    /// 既存の <see cref="Window"/> を MainWindow と同じ自前クローム形式
    /// (OS タイトルバー無し + <see cref="EditorTitleBar"/>)へ包み替えるヘルパ。
    /// コードで組む窓(ランチャ生成)は Content 設定後に呼ぶ。axaml の窓は
    /// ExtendClientArea 属性 + EditorTitleBar を直接書く方が宣言的で好ましい。
    /// </summary>
    public static class EditorWindowChrome
    {
        public static EditorTitleBar Attach(Window window)
        {
            window.ExtendClientAreaToDecorationsHint = true;
            window.ExtendClientAreaChromeHints = Avalonia.Platform.ExtendClientAreaChromeHints.NoChrome;
            window.ExtendClientAreaTitleBarHeightHint = 34;

            var titleBar = new EditorTitleBar();
            DockPanel.SetDock(titleBar, Dock.Top);

            object? content = window.Content;
            window.Content = null;
            var root = new DockPanel { Children = { titleBar } };
            if (content is Control control)
            {
                root.Children.Add(control);
            }

            // 最大化時に画面外へはみ出すクライアント領域ぶんを避ける(MainWindow の OffScreenMargin と同じ)。
            root.Margin = window.OffScreenMargin;
            window.PropertyChanged += (_, e) =>
            {
                if (e.Property == Window.OffScreenMarginProperty)
                {
                    root.Margin = window.OffScreenMargin;
                }
            };

            window.Content = root;
            return titleBar;
        }
    }
}
