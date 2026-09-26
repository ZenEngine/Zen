using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>
    /// チェック付きメニュー項目の共通作法: 押してもメニューを閉じない・表示は状態の真実から読み直す
    /// (連動して変わる兄弟も)。ラジオや普通の項目は従来どおり閉じる。
    /// </summary>
    public sealed class CheckMenuItemTests
    {
        private static (Window Window, ContextMenu Menu) Open(IReadOnlyList<MenuNode> nodes)
        {
            var target = new Border { Width = 50, Height = 50 };
            var window = new Window { Content = target, Width = 400, Height = 400 };
            window.Show();
            // ボタン基準の固定配置(表示フラグと同じ)。既定のポインタ配置だと、切り替えで大きさが変わるたびに
            // 最後に押した位置へ出し直されて座標がずれる。
            var menu = new ContextMenu
            {
                ItemsSource = AvaloniaMenuFactory.BuildItems(nodes),
                Placement = PlacementMode.BottomEdgeAlignedLeft,
                PlacementTarget = target,
            };
            target.ContextMenu = menu;
            menu.Open(target);
            Dispatcher.UIThread.RunJobs();
            return (window, menu);
        }

        private static int _clicks;

        /// <summary>
        /// 項目を押す。押す位置を毎回ずらす(ヘッドレスは時刻が進まないので、同じ位置の連打はダブルクリック扱いで
        /// 2 回目が項目に届かない)。
        /// </summary>
        private static void Click(MenuItem item)
        {
            var root = (TopLevel)item.GetVisualRoot()!;
            double x = item.Bounds.Width * (0.3 + 0.2 * (_clicks++ % 3));
            Point p = item.TranslatePoint(new Point(x, item.Bounds.Height / 2), root)!.Value;
            root.MouseDown(p, MouseButton.Left);
            root.MouseUp(p, MouseButton.Left);
            Dispatcher.UIThread.RunJobs();
        }

        private static MenuItem Item(ContextMenu menu, string header) =>
            menu.GetVisualDescendants().OfType<MenuItem>().Single(i => i.Header as string == header);

        [AvaloniaFact]
        public void CheckItem_StaysOpen_ReReadsTruth_AndRefreshesLinkedSiblings()
        {
            // 「全体」を切ると「Bloom」も外れる(表示フラグのポストプロセス全体と同じ連動)。
            bool all = true, bloom = true;
            int plainRuns = 0;
            var nodes = new List<MenuNode>
            {
                new() { Label = "All", IsChecked = all, ReadIsChecked = () => all,
                        Command = new Run(() => { all = !all; bloom = all; }) },
                new() { Label = "Bloom", IsChecked = bloom, ReadIsChecked = () => bloom,
                        Command = new Run(() => bloom = !bloom) },
                new() { Label = "Plain", Command = new Run(() => plainRuns++) },
            };
            (_, ContextMenu menu) = Open(nodes);

            Click(Item(menu, "All"));
            Assert.True(menu.IsOpen); // チェック項目は閉じない
            Assert.False(all);
            Assert.False(Item(menu, "All").IsChecked);
            Assert.False(Item(menu, "Bloom").IsChecked); // 連動した兄弟も読み直す

            Click(Item(menu, "Bloom"));
            Click(Item(menu, "Bloom")); // 開いたまま 2 回 = 元に戻る(組んだ時点の値を捕まえていない)
            Assert.False(bloom);
            Assert.False(Item(menu, "Bloom").IsChecked);
            Assert.True(menu.IsOpen);

            Click(Item(menu, "Plain"));
            Assert.Equal(1, plainRuns);
            Assert.False(menu.IsOpen); // 普通の項目は従来どおり閉じる
        }

        [AvaloniaFact]
        public void Create_TogglesThroughTheSetter_AndKeepsTheMenuOpen()
        {
            bool normalized = false;
            var target = new Border { Width = 50, Height = 50 };
            var window = new Window { Content = target, Width = 400, Height = 400 };
            window.Show();
            MenuItem item = CheckMenuItem.Create("Normalized View", () => normalized, v => normalized = v);
            var menu = new ContextMenu
            {
                ItemsSource = new List<Control> { item },
                Placement = PlacementMode.BottomEdgeAlignedLeft,
                PlacementTarget = target,
            };
            target.ContextMenu = menu;
            menu.Open(target);
            Dispatcher.UIThread.RunJobs();

            Click(item);
            Click(item);
            Click(item);
            Assert.True(normalized);
            Assert.True(item.IsChecked);
            Assert.True(menu.IsOpen);
        }

        [AvaloniaFact]
        public void CheckMenuNodes_TurnCategoriesIntoSectionHeaders()
        {
            bool grid = true, ssr = false;
            var items = new[]
            {
                new SearchPaletteItem { DisplayName = "グリッド", Detail = "エディタ", GetIsChecked = () => grid, SetIsChecked = v => grid = v },
                new SearchPaletteItem { DisplayName = "アイコン", Detail = "エディタ", GetIsChecked = () => true, SetIsChecked = _ => { } },
                new SearchPaletteItem { DisplayName = "SSR", Detail = "ライティング", GetIsChecked = () => ssr, SetIsChecked = v => ssr = v },
            };

            IReadOnlyList<MenuNode> nodes = CheckMenuNodes.FromItems(items);

            Assert.Equal(new[] { "[エディタ]", "グリッド", "アイコン", "[ライティング]", "SSR" },
                nodes.Select(n => n.IsSectionHeader ? $"[{n.Label}]" : n.Label));
            MenuNode ssrNode = nodes.Last();
            Assert.False(ssrNode.IsChecked);
            ssrNode.Command!.Execute(null);
            Assert.True(ssr);
            Assert.True(ssrNode.ReadIsChecked!());
        }

        private sealed class Run : System.Windows.Input.ICommand
        {
            private readonly System.Action _run;

            public Run(System.Action run) => _run = run;

            public event System.EventHandler? CanExecuteChanged { add { } remove { } }

            public bool CanExecute(object? parameter) => true;

            public void Execute(object? parameter) => _run();
        }
    }
}
