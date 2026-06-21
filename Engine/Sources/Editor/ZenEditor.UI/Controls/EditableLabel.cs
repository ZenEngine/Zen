using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// テキストラベル。通常は <see cref="TextBlock"/> 表示、ダブルクリックまたは <see cref="BeginEdit"/> で
    /// インライン編集(TextBox)に切替。Enter / フォーカスアウトで確定、Esc で取消。
    /// </summary>
    public class EditableLabel : UserControl
    {
        public static readonly StyledProperty<string?> TextProperty =
            AvaloniaProperty.Register<EditableLabel, string?>(
                nameof(Text), defaultBindingMode: BindingMode.TwoWay);

        private readonly TextBlock _label = new() { VerticalAlignment = VerticalAlignment.Center };
        private readonly TextBox _box = new()
        {
            IsVisible = false,
            MinHeight = 0,
            Padding = new Thickness(2, 0),
            VerticalAlignment = VerticalAlignment.Center,
        };
        private bool _editing;

        public EditableLabel()
        {
            Padding = new Thickness(0);
            var grid = new Grid();
            grid.Children.Add(_label);
            grid.Children.Add(_box);
            Content = grid;

            _label.Bind(TextBlock.TextProperty, new Binding(nameof(Text)) { Source = this });

            DoubleTapped += OnDoubleTapped;
            _box.KeyDown += OnBoxKeyDown;
            _box.LostFocus += (_, _) => Commit();
        }

        public string? Text
        {
            get => GetValue(TextProperty);
            set => SetValue(TextProperty, value);
        }

        /// <summary>編集を開始する(F2 等から呼ぶ)。</summary>
        public void BeginEdit()
        {
            if (_editing)
            {
                return;
            }
            _editing = true;
            _box.Text = Text ?? string.Empty;
            _box.IsVisible = true;
            _label.IsVisible = false;
            _box.Focus();
            _box.SelectAll();
        }

        private void OnDoubleTapped(object? sender, TappedEventArgs e)
        {
            BeginEdit();
            e.Handled = true; // GroupingNode 側の操作を抑止。
        }

        private void OnBoxKeyDown(object? sender, KeyEventArgs e)
        {
            if (e.Key == Key.Enter)
            {
                Commit();
                e.Handled = true;
            }
            else if (e.Key == Key.Escape)
            {
                Cancel();
                e.Handled = true;
            }
        }

        private void Commit()
        {
            if (!_editing)
            {
                return;
            }
            _editing = false;
            Text = _box.Text;
            _box.IsVisible = false;
            _label.IsVisible = true;
        }

        private void Cancel()
        {
            if (!_editing)
            {
                return;
            }
            _editing = false;
            _box.IsVisible = false;
            _label.IsVisible = true;
        }
    }
}
