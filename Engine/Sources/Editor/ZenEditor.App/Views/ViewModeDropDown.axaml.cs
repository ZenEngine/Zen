using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Styling;
using ZenEditor.App.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>表示モードのネスト式ドロップダウン(DataContext = ViewModeMenuViewModel)。</summary>
    public partial class ViewModeDropDown : UserControl
    {
        public ViewModeDropDown()
        {
            InitializeComponent();
            // ネスト: グループ MenuItem が生成する子コンテナにも同じテーマを使わせる(自己参照)。
            // XAML の DynamicResource はリソース探索(ポップアップ→配置先の木)に依存して解決されない
            // ことがあるため、テーマ自身をオブジェクト参照で Setter に足す(探索不要・木の形に非依存)。
            if (Resources["ViewModeMenuItemTheme"] is ControlTheme theme
                && !theme.Setters.OfType<Setter>().Any(s => s.Property == ItemsControl.ItemContainerThemeProperty))
            {
                theme.Setters.Add(new Setter(ItemsControl.ItemContainerThemeProperty, theme));
            }
            DataContextChanged += (_, _) => RebuildItems();
            RebuildItems();
        }

        /// <summary>
        /// メニューの並び = 最上段のノード + 区分(<see cref="ViewModeNode.Section"/>)が変わる所の見出し。
        /// ノードはテーマが MenuItem に包む(選択・●の束縛はそのまま)。見出しは区切りなので包まれない。
        /// </summary>
        private void RebuildItems()
        {
            if (Button.Flyout is not MenuFlyout flyout)
            {
                return;
            }
            if (DataContext is not ViewModeMenuViewModel vm)
            {
                flyout.ItemsSource = null;
                return;
            }
            flyout.ItemsSource = WithSectionHeaders(vm.Roots);
        }

        internal static List<object> WithSectionHeaders(IReadOnlyList<ViewModeNode> roots)
        {
            var items = new List<object>(roots.Count + 4);
            string? section = null;
            foreach (ViewModeNode node in roots)
            {
                if (node.Section != null && node.Section != section)
                {
                    items.Add(new MenuSectionHeader(node.Section));
                }
                section = node.Section;
                items.Add(node);
            }
            return items;
        }
    }
}
