using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Presenters;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Markup.Xaml.Styling;
using Avalonia.Media;
using Avalonia.Platform;
using Avalonia.VisualTree;

namespace ZenEditor.Controls
{
    /// <summary>ダイアログのボタン種別(見た目と既定/キャンセルの結線を決める)。</summary>
    public enum ZenDialogButtonKind
    {
        /// <summary>通常のボタン。</summary>
        Secondary,
        /// <summary>主操作(アクセント色 + Enter で発火)。1 ダイアログに 1 つ。</summary>
        Primary,
        /// <summary>取り消し(Esc で発火)。1 ダイアログに 1 つ。</summary>
        Cancel,
    }

    /// <summary>
    /// エディタ共通のダイアログ窓。**見た目と作法をここに 1 つだけ持つ**ための土台で、個々のダイアログは
    /// 本文(と必要ならヘッダ)を渡してボタンを足すだけにする。
    ///
    /// 揃えるもの:
    ///  - **自前クローム**(OS のタイトルバーを使わない)= メインウィンドウ/アセットエディタ窓と同じ暗い枠。
    ///    素の <see cref="Window"/> だと Windows 11 の標準キャプション(白・別フォント・別高さ)が暗い本体に乗って
    ///    「別アプリの窓」に見える。ダイアログなので最小化/最大化は持たず、閉じるだけ。
    ///  - **骨格**: ヘッダ(任意)/ 本文(既定 16px 余白)/ フッタ(右寄せのボタン列)。余白とボタン幅が
    ///    ダイアログごとにばらつかない。
    ///  - **作法**: Esc で閉じる(Cancel ボタンがあればそれ、無ければ単に閉じる)、Enter で Primary、
    ///    タスクバーに出さない、**サイズが決まってから**オーナー中央へ置く
    ///    (<see cref="WindowStartupLocation.CenterOwner"/> は SizeToContent と併せると確定前に配置されてずれる)。
    ///
    /// 色は <c>ZenControls*</c> のリソースキー(Controls の既定 + ホスト App の上書き)だけを使う = 色を直書きしない。
    /// 置き場所が ZenEditor.UI ではなく Controls なのは、ColorPicker のような下位モジュールのダイアログからも
    /// 使えるようにするため(UI → Controls の一方向依存は保つ)。
    /// </summary>
    public class ZenDialogWindow : Window
    {
        private const double TitleBarHeight = 34;

        private readonly DockPanel _root;
        private readonly TextBlock _titleText;
        private readonly Border _headerHost;
        private readonly ContentPresenter _headerPresenter;
        private readonly ContentPresenter _bodyPresenter;
        private readonly Border _footerHost;
        private readonly ContentPresenter _footerLeftPresenter;
        private readonly StackPanel _buttonHost;
        private readonly List<Button> _buttons = new();
        private Button? _cancelButton;

        public ZenDialogWindow()
        {
            ControlResources.Ensure(); // ZenControls* の既定(ホスト App が未定義のときだけ入る)
            Styles.Add(new StyleInclude(new Uri("avares://ZenEditor.Controls/Chrome/"))
            {
                Source = new Uri("avares://ZenEditor.Controls/Chrome/ZenDialogStyles.axaml"),
            });

            ExtendClientAreaToDecorationsHint = true;
            ExtendClientAreaChromeHints = ExtendClientAreaChromeHints.NoChrome;
            ExtendClientAreaTitleBarHeightHint = TitleBarHeight;
            CanResize = false;
            ShowInTaskbar = false;
            SizeToContent = SizeToContent.WidthAndHeight;
            // 自前で中央へ置く(Opened で実寸を見てから)。CenterOwner は SizeToContent と噛み合わない。
            WindowStartupLocation = WindowStartupLocation.Manual;
            this.BindDynamic(BackgroundProperty, "ZenControlsWindowBrush");

            _titleText = new TextBlock
            {
                FontSize = 12,
                Opacity = 0.75,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(12, 0, 8, 0),
            };
            Control titleBar = BuildTitleBar(_titleText);
            DockPanel.SetDock(titleBar, Dock.Top);

            _headerPresenter = new ContentPresenter();
            _headerHost = new Border
            {
                BorderThickness = new Thickness(0, 0, 0, 1),
                Padding = new Thickness(16, 12),
                IsVisible = false,
                Child = _headerPresenter,
            };
            _headerHost.BindDynamic(Border.BackgroundProperty, "ZenControlsHeaderBrush");
            _headerHost.BindDynamic(Border.BorderBrushProperty, "ZenControlsBorderDarkBrush");
            DockPanel.SetDock(_headerHost, Dock.Top);

            _buttonHost = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
                HorizontalAlignment = HorizontalAlignment.Right,
            };
            DockPanel.SetDock(_buttonHost, Dock.Right);
            _footerLeftPresenter = new ContentPresenter { VerticalAlignment = VerticalAlignment.Center, IsVisible = false };
            DockPanel.SetDock(_footerLeftPresenter, Dock.Left);
            _footerHost = new Border
            {
                BorderThickness = new Thickness(0, 1, 0, 0),
                Padding = new Thickness(12, 8),
                IsVisible = false, // ボタンを足したら出す
                Child = new DockPanel { LastChildFill = false, Children = { _footerLeftPresenter, _buttonHost } },
            };
            _footerHost.BindDynamic(Border.BackgroundProperty, "ZenControlsHeaderBrush");
            _footerHost.BindDynamic(Border.BorderBrushProperty, "ZenControlsBorderDarkBrush");
            DockPanel.SetDock(_footerHost, Dock.Bottom);

            _bodyPresenter = new ContentPresenter { Margin = new Thickness(16) };

            _root = new DockPanel { Children = { titleBar, _headerHost, _footerHost, _bodyPresenter } };
            Content = _root;

            Opened += (_, _) => CenterOnOwner();
        }

        /// <summary>本文の余白(既定 16px)。端まで使うダイアログ(ピッカー等)は 0 にして自前で持つ。</summary>
        public Thickness BodyPadding
        {
            get => _bodyPresenter.Margin;
            set => _bodyPresenter.Margin = value;
        }

        /// <summary>本文(必須)。</summary>
        public void SetBody(object? body) => _bodyPresenter.Content = body;

        /// <summary>タイトル帯の下に出す見出し(任意)。製品名やアセット名など、本文と分けたいもの。</summary>
        public void SetHeader(object? header)
        {
            _headerPresenter.Content = header;
            _headerHost.IsVisible = header != null;
        }

        /// <summary>
        /// フッタへボタンを足す(追加順に左から = 右寄せの並び)。Primary は Enter、Cancel は Esc で発火する。
        /// 返り値へ <c>IsEnabled</c> 等を後から設定してよい(入力検証のあるダイアログ用)。
        /// </summary>
        public Button AddButton(string text, ZenDialogButtonKind kind = ZenDialogButtonKind.Secondary, Action? onClick = null)
        {
            var button = new Button { Content = text };
            if (onClick != null)
            {
                button.Click += (_, _) => onClick();
            }
            return AddButton(button, kind);
        }

        /// <summary>
        /// 組み立て済みのボタンをフッタへ足す(有効/無効を他所で制御するボタン用。
        /// 幅と既定/キャンセルの結線はここで揃える)。
        /// </summary>
        public Button AddButton(Button button, ZenDialogButtonKind kind = ZenDialogButtonKind.Secondary)
        {
            if (double.IsNaN(button.MinWidth) || button.MinWidth < 96)
            {
                button.MinWidth = 96;
            }
            button.IsDefault = kind == ZenDialogButtonKind.Primary;
            button.IsCancel = kind == ZenDialogButtonKind.Cancel;
            if (kind == ZenDialogButtonKind.Primary)
            {
                button.Classes.Add("dialogPrimary");
            }
            if (kind == ZenDialogButtonKind.Cancel)
            {
                _cancelButton = button;
            }
            _buttons.Add(button);
            _buttonHost.Children.Add(button);
            _footerHost.IsVisible = true;
            return button;
        }

        /// <summary>フッタのボタン(追加順)。後から有効/無効を切り替える呼び出し側とテストのため。</summary>
        public IReadOnlyList<Button> Buttons => _buttons;

        /// <summary>
        /// フッタの**左端**へ置く内容(任意)。主操作ではない補助(「全選択/全解除」「既定に戻す」など)を
        /// 右のボタン列と視覚的に分けるため。
        /// </summary>
        public void SetFooterLeft(object? content)
        {
            _footerLeftPresenter.Content = content;
            _footerLeftPresenter.IsVisible = content != null;
            if (content != null)
            {
                _footerHost.IsVisible = true;
            }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            // Esc: Cancel ボタンがあれば Button.IsCancel が拾う。無いダイアログ(About 等)でも閉じられるようにする。
            if (!e.Handled && e.Key == Key.Escape && _cancelButton == null)
            {
                Close();
                e.Handled = true;
            }
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == TitleProperty)
            {
                _titleText.Text = Title;
            }
            else if (change.Property == OffScreenMarginProperty)
            {
                _root.Margin = OffScreenMargin;
            }
        }

        private Control BuildTitleBar(TextBlock titleText)
        {
            var close = new Button
            {
                Content = "", // Segoe Fluent の ×
                Width = 46,
                Height = TitleBarHeight,
                Padding = new Thickness(0),
                Margin = new Thickness(0),
                Background = Brushes.Transparent,
                BorderThickness = new Thickness(0),
                CornerRadius = new CornerRadius(0),
                FontFamily = new FontFamily("Segoe Fluent Icons,Segoe MDL2 Assets"),
                FontSize = 10,
                HorizontalContentAlignment = HorizontalAlignment.Center,
                VerticalContentAlignment = VerticalAlignment.Center,
            };
            close.Classes.Add("dialogCaptionClose");
            close.Click += (_, _) => Close();

            var grid = new Grid
            {
                ColumnDefinitions = new ColumnDefinitions("*,Auto"),
                Children = { titleText, close },
            };
            Grid.SetColumn(close, 1);

            var bar = new Border
            {
                Height = TitleBarHeight,
                Child = grid,
            };
            bar.BindDynamic(Border.BackgroundProperty, "ZenControlsTitleBarBrush");
            // タイトル帯を掴んで移動(ボタン上は除く)。ダイアログなのでダブルクリック最大化は持たない。
            bar.PointerPressed += (_, e) =>
            {
                if (!IsInsideButton(e.Source as Visual) && e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
                {
                    BeginMoveDrag(e);
                }
            };
            return bar;
        }

        private static bool IsInsideButton(Visual? source)
        {
            for (Visual? v = source; v != null; v = v.GetVisualParent())
            {
                if (v is Button)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>
        /// オーナーの中央へ置く。**実寸が決まった後**(Opened)に呼ぶこと = SizeToContent で高さが後から
        /// 決まるダイアログでもずれない。オーナーが無い(ヘッドレス等)ときは何もしない。
        /// </summary>
        private void CenterOnOwner()
        {
            if (Owner is not Window owner)
            {
                return;
            }
            Size ownerSize = owner.FrameSize ?? owner.ClientSize;
            Size selfSize = FrameSize ?? ClientSize;
            if (ownerSize.Width <= 0 || selfSize.Width <= 0)
            {
                return;
            }
            double scaling = owner.DesktopScaling > 0 ? owner.DesktopScaling : 1.0;
            Position = new PixelPoint(
                owner.Position.X + (int)Math.Round((ownerSize.Width - selfSize.Width) * scaling / 2),
                owner.Position.Y + (int)Math.Round((ownerSize.Height - selfSize.Height) * scaling / 2));
        }
    }

    internal static class ZenDialogBindingExtensions
    {
        /// <summary>DynamicResource で色を引く(ホスト App がキーを上書きしていればそちらが勝つ)。 </summary>
        public static void BindDynamic(this AvaloniaObject target, AvaloniaProperty property, string resourceKey)
        {
            target.Bind(property, new Avalonia.Markup.Xaml.MarkupExtensions.DynamicResourceExtension(resourceKey));
        }
    }
}
