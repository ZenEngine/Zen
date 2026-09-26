using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Shapes;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;

namespace ZenEditor.UI
{
    /// <summary>
    /// 検索ボックスのクリアボタン(OS や他のエディタと同じ作法): 文字が入っている間だけ右端に × を出し、
    /// 押すと中身を消す(フォーカスは検索欄に残す = そのまま打ち直せる)。
    /// 使い方: テーマの <c>TextBox.search</c> が既定で有効にする。クラスを付けない検索欄は
    /// <c>ui:SearchBox.IsClearable="True"</c>(コードなら <see cref="SetIsClearable"/>)。
    /// ボタンは <c>InnerRightContent</c> に置くので、そこを既に使っている TextBox には付けない。
    /// </summary>
    public static class SearchBox
    {
        /// <summary>クリアボタンの見た目を当てるためのクラス(テーマが色・ホバーを決める)。</summary>
        public const string ClearButtonClass = "searchClear";

        public static readonly AttachedProperty<bool> IsClearableProperty =
            AvaloniaProperty.RegisterAttached<TextBox, bool>("IsClearable", typeof(SearchBox));

        public static void SetIsClearable(TextBox textBox, bool value) => textBox.SetValue(IsClearableProperty, value);

        public static bool GetIsClearable(TextBox textBox) => textBox.GetValue(IsClearableProperty);

        static SearchBox()
        {
            IsClearableProperty.Changed.AddClassHandler<TextBox>(OnIsClearableChanged);
        }

        private static void OnIsClearableChanged(TextBox textBox, AvaloniaPropertyChangedEventArgs e)
        {
            if (e.GetNewValue<bool>())
            {
                if (textBox.InnerRightContent == null)
                {
                    textBox.InnerRightContent = CreateClearButton(textBox);
                }
            }
            else if (textBox.InnerRightContent is Button { Classes: var classes } && classes.Contains(ClearButtonClass))
            {
                textBox.InnerRightContent = null;
            }
        }

        private static Button CreateClearButton(TextBox textBox)
        {
            var cross = new Avalonia.Controls.Shapes.Path
            {
                Data = Geometry.Parse("M0,0 L7,7 M7,0 L0,7"),
                StrokeThickness = 1.4,
                StrokeLineCap = PenLineCap.Round,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center,
            };
            var button = new Button
            {
                Content = cross,
                Width = 18,
                Height = 18,
                Padding = new Thickness(0),
                Margin = new Thickness(0, 0, 3, 0),
                MinHeight = 0,
                MinWidth = 0,
                VerticalAlignment = VerticalAlignment.Center,
                Background = Brushes.Transparent,
                BorderThickness = new Thickness(0),
                Focusable = false, // 押してもフォーカスは検索欄のまま
                IsTabStop = false,
                Cursor = new Cursor(StandardCursorType.Arrow),
                IsVisible = !string.IsNullOrEmpty(textBox.Text),
            };
            button.Classes.Add(ClearButtonClass);
            ToolTip.SetTip(button, "Clear");
            // 線の色はボタンの前景(テーマの searchClear が決める)に従う。
            cross.Bind(Shape.StrokeProperty, button.GetObservable(TemplatedControl.ForegroundProperty));

            textBox.PropertyChanged += (_, args) =>
            {
                if (args.Property == TextBox.TextProperty)
                {
                    button.IsVisible = !string.IsNullOrEmpty(textBox.Text);
                }
            };
            button.Click += (_, _) =>
            {
                textBox.Clear();
                textBox.Focus();
            };
            return button;
        }
    }
}
