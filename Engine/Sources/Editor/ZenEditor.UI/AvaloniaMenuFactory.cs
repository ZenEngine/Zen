using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>中立の <see cref="MenuNode"/> 列を Avalonia の MenuItem/Separator へ変換する。</summary>
    public static class AvaloniaMenuFactory
    {
        public static List<Control> BuildItems(IReadOnlyList<MenuNode> nodes)
        {
            var result = new List<Control>(nodes.Count);
            foreach (MenuNode node in nodes)
            {
                if (node.IsSeparator)
                {
                    result.Add(new Separator());
                    continue;
                }

                var item = new MenuItem
                {
                    Header = node.Label,
                    IsEnabled = node.IsEnabled,
                };

                // チェック可能項目(トグル)。状態の真実はコマンド側=クリックで実行→メニュー再構築で反映。
                if (node.IsChecked is { } isChecked)
                {
                    item.ToggleType = MenuItemToggleType.CheckBox;
                    item.IsChecked = isChecked;
                }

                // ショートカット表示（右寄せ）。発火はしない=表示専用。実発火は InputManager に集約。
                if (node.InputGesture is { } chord)
                {
                    item.InputGesture = KeyChordInterop.ToGesture(chord);
                }

                if (!string.IsNullOrEmpty(node.Icon))
                {
                    item.Icon = new TextBlock
                    {
                        Text = node.Icon,
                        HorizontalAlignment = HorizontalAlignment.Center,
                        VerticalAlignment = VerticalAlignment.Center,
                    };
                }

                if (node.Children.Count > 0)
                {
                    item.ItemsSource = BuildItems(node.Children);
                }
                else if (node.Command != null)
                {
                    item.Command = node.Command;
                }

                result.Add(item);
            }
            return result;
        }
    }
}
