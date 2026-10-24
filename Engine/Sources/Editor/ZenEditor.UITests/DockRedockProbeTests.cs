using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Markup.Xaml.Styling;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Dock.Settings;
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
    /// 浮かせた Outliner を「ビューポートの左」へ戻す経路の検証(HostWindow の移動ドラッグが内部で行うことを再現):
    /// メイン DockControl をビューポート内の点でヒットテスト → IsDropArea 付きコントロール → DockManager.ValidateDock。
    /// </summary>
    public class DockRedockProbeTests
    {
        private readonly ITestOutputHelper _out;
        public DockRedockProbeTests(ITestOutputHelper output) => _out = output;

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

        [AvaloniaFact]
        public void FloatedOutliner_CanBeValidatedLeftOfViewport()
        {
            var app = Application.Current!;
            if (!app.Styles.OfType<StyleInclude>().Any(s => s.Source?.ToString().Contains("DockFluentTheme") == true))
            {
                app.Styles.Add(new StyleInclude(new System.Uri("avares://ZenEditor.UITests/"))
                {
                    Source = new System.Uri("avares://Dock.Avalonia/Themes/DockFluentTheme.axaml"),
                });
            }
            var factory = new DockFactory(new DelegatePaneFactory<object>(() => new object()), new DelegatePaneFactory<object>(() => new object()), new object(), new object(), new object(), new object());
            IRootDock root = factory.CreateLayout();
            factory.InitLayout(root);
            var dockControl = new DockControl { Factory = factory, Layout = root };
            var window = new Window { Width = 1600, Height = 900, Content = dockControl };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();

            ITool outliner = All(root).OfType<ITool>().First(t => t.Id == "Outliner");
            factory.FloatDockable(outliner);
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();

            IDockWindow floatWindow = root.Windows!.Single();
            IRootDock floatRoot = floatWindow.Layout!;
            IDockable? source = floatRoot.ActiveDockable;
            _out.WriteLine($"float ActiveDockable = {source?.GetType().Name} id={source?.Id}");
            Assert.NotNull(source);

            // ビューポート ToolControl の中心でヒットテスト(HostWindowState.Moved と同じ: IsDropArea を持つ最初のコントロール)。
            ToolControl viewportTc = window.GetVisualDescendants().OfType<ToolControl>()
                .First(tc => tc.DataContext is IToolDock d && d.VisibleDockables!.Any(v => v.Id == "Viewport"));
            Point center = viewportTc.TranslatePoint(new Point(viewportTc.Bounds.Width / 2, viewportTc.Bounds.Height / 2), dockControl)!.Value;
            _out.WriteLine($"viewport bounds={viewportTc.Bounds} center(in DockControl)={center}");
            var hits = dockControl.GetVisualsAt(center).OfType<Control>().ToList();
            _out.WriteLine("hits: " + string.Join(" > ", hits.Select(h => h.GetType().Name + (h.GetValue(DockProperties.IsDropAreaProperty) ? "[drop]" : ""))));
            Control? drop = hits.FirstOrDefault(h => h.GetValue(DockProperties.IsDropAreaProperty));
            Assert.NotNull(drop);
            Assert.True(drop!.GetValue(DockProperties.IsDropEnabledProperty), "drop area is not drop-enabled");
            var target = drop.DataContext as IDockable;
            _out.WriteLine($"drop target = {target?.GetType().Name} id={target?.Id}");
            Assert.NotNull(target);

            var manager = new DockManager(new DockService());
            bool okLeft = manager.ValidateDockable(source!, target!, DragAction.Move, DockOperation.Left, bExecute: false);
            bool okFill = manager.ValidateDockable(source!, target!, DragAction.Move, DockOperation.Fill, bExecute: false);
            _out.WriteLine($"validate Left={okLeft} Fill={okFill}");
            Assert.True(okLeft, "Left drop onto viewport dock rejected");

            // 実行して構造を確認。
            Assert.True(manager.ValidateDockable(source!, target!, DragAction.Move, DockOperation.Left, bExecute: true));
            Assert.Contains(outliner, All(root));
            IDock owner = (IDock)outliner.Owner!;
            IDock split = (IDock)owner.Owner!;
            _out.WriteLine($"after: owner={owner.GetType().Name} parent={split.GetType().Name} siblings={string.Join(",", split.VisibleDockables!.Select(v => v.Id))}");
            window.Close();
        }
    }
}
