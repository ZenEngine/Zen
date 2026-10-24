using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Markup.Xaml.Styling;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Dock.Avalonia.Controls;
using Dock.Model;
using Dock.Model.Controls;
using Dock.Model.Core;
using Xunit;
using Xunit.Abstractions;
using ZenEditor.App.Docking;
using ZenEditor.UI.Panes;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Outliner を Details の右へドッキングしたとき、描画後の ToolControl が両方とも幅を持つこと
    /// (モデルは 50/50 で正しい = 潰れるなら描画層)。Zen テーマ有り/無しで切り分ける。
    /// </summary>
    public class DockSplitRenderTests
    {
        private readonly ITestOutputHelper _out;
        public DockSplitRenderTests(ITestOutputHelper output) => _out = output;

        private static System.Collections.Generic.IEnumerable<IDockable> All(IDockable d)
        {
            yield return d;
            if (d is IDock dock && dock.VisibleDockables != null)
            {
                foreach (IDockable c in dock.VisibleDockables)
                {
                    foreach (IDockable x in All(c)) { yield return x; }
                }
            }
        }

        private (double Outliner, double Target, string Log) Run(bool zenTheme, string targetDockId, DockOperation operation, string targetToolId)
        {
            var factory = new DockFactory(new DelegatePaneFactory<object>(() => new object()), new DelegatePaneFactory<object>(() => new object()), new object(), new object(), new object(), new object());
            IRootDock root = factory.CreateLayout();
            factory.InitLayout(root);

            // Dock のテーマ(ControlTheme + DataTemplates)は実アプリ同様に Application レベルへ 1 回だけ入れる。
            var app = Application.Current!;
            if (!app.Styles.OfType<StyleInclude>().Any(s => s.Source?.ToString().Contains("DockFluentTheme") == true))
            {
                app.Styles.Add(new StyleInclude(new System.Uri("avares://ZenEditor.UITests/"))
                {
                    Source = new System.Uri("avares://Dock.Avalonia/Themes/DockFluentTheme.axaml"),
                });
            }
            var dockControl = new DockControl { Factory = factory, Layout = root };
            var window = new Window { Width = 1600, Height = 900, Content = dockControl };
            if (zenTheme)
            {
                window.Styles.Add(new StyleInclude(new System.Uri("avares://ZenEditor.UITests/"))
                {
                    Source = new System.Uri("avares://ZenEditor.App/Themes/ZenDarkTheme.axaml"),
                });
            }
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();

            ITool outliner = All(root).OfType<ITool>().First(d => d.Id == "Outliner");
            IToolDock targetDock = All(root).OfType<IToolDock>().First(d => d.Id == targetDockId);
            var manager = new DockManager(new DockService());
            Assert.True(manager.ValidateTool(outliner, targetDock, DragAction.Move, operation, bExecute: true));

            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();

            var sb = new System.Text.StringBuilder();
            double outW = -1, detW = -1;
            foreach (ToolControl tc in window.GetVisualDescendants().OfType<ToolControl>())
            {
                var dock = tc.DataContext as IToolDock;
                string ids = dock?.VisibleDockables == null ? "?" : string.Join(",", dock.VisibleDockables.Select(v => v.Id));
                sb.AppendLine($"ToolControl[{ids}] bounds={tc.Bounds} prop={dock?.Proportion}");
                if (ids.Contains("Outliner")) { outW = tc.Bounds.Width; }
                if (ids.Contains(targetToolId)) { detW = tc.Bounds.Width; }
            }
            foreach (ProportionalStackPanel p in window.GetVisualDescendants().OfType<ProportionalStackPanel>())
            {
                sb.AppendLine($"PSP {p.Orientation} bounds={p.Bounds} children=" + string.Join(" | ",
                    p.Children.Select(c => $"{c.GetType().Name}:{c.Bounds.Width:F0}x{c.Bounds.Height:F0} prop={ProportionalStackPanel.GetProportion(c):F3}")));
            }
            sb.AppendLine("--- visual tree (top 60) ---");
            foreach (Visual v in window.GetVisualDescendants().Take(60))
            {
                sb.AppendLine($"{v.GetType().Name} {v.Bounds.Width:F0}x{v.Bounds.Height:F0}");
            }
            System.IO.File.WriteAllText(
                System.IO.Path.Combine(System.IO.Path.GetTempPath(), $"docksplit_{targetDockId}_{(zenTheme ? "zen" : "stock")}.log"), sb.ToString());
            window.Close();
            return (outW, detW, sb.ToString());
        }

        [AvaloniaFact]
        public void OutlinerRightOfDetails_StockDockTheme_BothHaveWidth()
        {
            var (o, d, log) = Run(zenTheme: false, "DetailDock", DockOperation.Right, "DetailPanel");
            _out.WriteLine(log);
            Assert.True(o > 50, $"Outliner width={o}");
            Assert.True(d > 50, $"Details width={d}");
        }

        [AvaloniaFact]
        public void OutlinerRightOfDetails_ZenTheme_BothHaveWidth()
        {
            var (o, d, log) = Run(zenTheme: true, "DetailDock", DockOperation.Right, "DetailPanel");
            _out.WriteLine(log);
            Assert.True(o > 50, $"Outliner width={o}");
            Assert.True(d > 50, $"Details width={d}");
        }

        [AvaloniaFact]
        public void OutlinerLeftOfViewport_ZenTheme_BothHaveWidth()
        {
            // ビューポート(ネイティブホスト側)の列でも同じ分割経路が潰れないこと。
            var (o, v, log) = Run(zenTheme: true, "ViewportDock", DockOperation.Left, "Viewport");
            _out.WriteLine(log);
            Assert.True(o > 50, $"Outliner width={o}");
            Assert.True(v > 50, $"Viewport width={v}");
        }
    }
}
