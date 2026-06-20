using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Input;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.UI;

namespace ZenEditor.App
{
    public partial class MainWindow : Window
    {
        private Menu _mainMenu = null!;
        private InputManager? _input;

        public MainWindow()
        {
            InitializeComponent();
            _mainMenu = this.FindControl<Menu>("MainMenu")!;

            // タイトルバー領域でウィンドウをドラッグ移動 / ダブルクリックで最大化。
            var titleBar = this.FindControl<Grid>("TitleBar")!;
            titleBar.PointerPressed += OnTitleBarPointerPressed;
            titleBar.DoubleTapped += OnTitleBarDoubleTapped;

            // 自前キャプションボタン。
            this.FindControl<Button>("MinimizeButton")!.Click += (_, _) => WindowState = WindowState.Minimized;
            this.FindControl<Button>("MaximizeButton")!.Click += (_, _) => ToggleMaximize();
            this.FindControl<Button>("CloseButton")!.Click += (_, _) => Close();

            BuildMenu();
            if (EditorUI.Menus != null)
            {
                EditorUI.Menus.Changed += () => Dispatcher.UIThread.Post(BuildMenu);
            }

            // ショートカットの単一窓口。各コントロールへ KeyBinding を撒かず、ここで keymap を解決する。
            if (EditorUI.Services is { } services)
            {
                _input = new InputManager(
                    this,
                    services.GetRequiredService<ICommandRegistry>(),
                    services.GetRequiredService<IKeymap>(),
                    services.GetRequiredService<IContextKeyService>(),
                    services.GetRequiredService<ISelectionService>());

                // Undo/Redo の可否が変わったらメニューの活性表示を更新する(Edit > Undo/Redo)。
                services.GetRequiredService<IUndoService>().Changed +=
                    () => Dispatcher.UIThread.Post(BuildMenu);
            }

            // ブラウザ/VS 風: フォーカス不可な背景(空白・ラベル等)をクリックしたら、
            // 入力中の TextBox 等からフォーカスを外す。トンネルで最初に見て、子が
            // Handled にしても拾えるよう handledEventsToo を付ける。
            AddHandler(
                PointerPressedEvent,
                OnGlobalPointerPressedClearFocus,
                Avalonia.Interactivity.RoutingStrategies.Tunnel,
                handledEventsToo: true);
        }

        // クリック先(とその祖先)に focusable な要素が無い=背景クリックならフォーカス解除。
        private void OnGlobalPointerPressedClearFocus(object? sender, PointerPressedEventArgs e)
        {
            for (Visual? v = e.Source as Visual; v != null; v = v.GetVisualParent())
            {
                if (v is InputElement { Focusable: true })
                {
                    return; // ボタン・TextBox・行など focusable 上のクリックは通常処理に任せる。
                }
            }
            FocusManager?.ClearFocus();
        }

        private void ToggleMaximize()
        {
            WindowState = WindowState == WindowState.Maximized
                ? WindowState.Normal
                : WindowState.Maximized;
        }

        protected override void OnPropertyChanged(Avalonia.AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == WindowStateProperty &&
                this.FindControl<Button>("MaximizeButton") is { } maxButton)
            {
                // 最大化中は「元に戻す」グリフへ切り替える。
                maxButton.Content = WindowState == WindowState.Maximized ? "" : "";
            }
        }

        private void OnTitleBarPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            // メニュー・ボタン上は除外し、タイトル文字や空き領域を掴んだときだけ移動。
            if (!IsFromMenuOrButton(e.Source) &&
                e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                BeginMoveDrag(e);
            }
        }

        private void OnTitleBarDoubleTapped(object? sender, TappedEventArgs e)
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
                if (v is MenuItem or Menu or Button)
                {
                    return true;
                }
            }
            return false;
        }

        private void BuildMenu()
        {
            IMenuService? menus = EditorUI.Menus;
            if (menus == null)
            {
                return;
            }

            var ctx = new CommandContext
            {
                Services = EditorUI.Services!,
                Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
            };
            IReadOnlyList<MenuNode> nodes = menus.Build(MenuIds.MainMenu, ctx);
            // トップレベルのメニューバーでは区切り線は描画しない（横並びで不自然なため）。
            var topLevel = new List<MenuNode>();
            foreach (MenuNode n in nodes)
            {
                if (!n.IsSeparator) { topLevel.Add(n); }
            }
            _mainMenu.ItemsSource = AvaloniaMenuFactory.BuildItems(topLevel);
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
