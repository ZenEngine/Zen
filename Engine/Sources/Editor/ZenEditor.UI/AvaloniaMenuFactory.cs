using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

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
                if (node.IsSectionHeader)
                {
                    result.Add(new MenuSectionHeader(node.Label));
                    continue;
                }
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

                // チェック可能項目(トグル)。押しても閉じず、表示は実行後に状態の真実から読み直す(エディタ共通の作法)。
                if (node.IsChecked is { } isChecked)
                {
                    ZenEditor.Controls.CheckMenuItem.MakeCheckable(item, node.ReadIsChecked ?? (() => isChecked));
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
                    // サブメニューは項目数が多ければ検索欄つきになる(閾値判定は MenuSearch 側)。
                    item.ItemsSource = BuildItemsWithSearch(node.Children);
                }
                else if (node.Command != null)
                {
                    item.Command = node.Command;
                }

                result.Add(item);
            }
            return result;
        }

        /// <summary>
        /// <see cref="BuildItems"/> + 総項目数(サブメニュー含む再帰)が閾値を超えるときだけ
        /// 先頭に検索欄を自動挿入する。閾値は既定 <see cref="MenuSearch.DefaultThreshold"/>、
        /// 使用箇所ごとに上書き可(0 = 空でなければ常時表示)。
        /// 戻り値はそのまま ItemsSource へ渡す(検索中は中身が平坦な一致リストへ入れ替わる)。
        /// メニューバーの最上段(横並び)には使わない=ルートは <see cref="BuildItems"/> のまま。
        /// </summary>
        public static IEnumerable<Control> BuildItemsWithSearch(
            IReadOnlyList<MenuNode> nodes, int threshold = MenuSearch.DefaultThreshold)
        {
            List<Control> items = BuildItems(nodes);
            return MenuSearch.ShouldOfferSearch(nodes, threshold)
                ? MenuSearchRow.WrapWithSearch(nodes, items)
                : items;
        }
    }
}
