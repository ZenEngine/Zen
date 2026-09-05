using System.Linq;
using System.Text;
using Dock.Model;
using Dock.Model.Controls;
using Dock.Model.Core;
using Xunit;
using Xunit.Abstractions;
using ZenEditor.App.Docking;
using ZenEditor.UI.Panes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Dock レイアウトのドラッグ分割(モデル層)。Outliner を Details の右へドッキングしたとき、
    /// 結果の ProportionalDock で Outliner 側が潰れない(Proportion が 0 や不正にならない)こと。
    /// </summary>
    public class DockLayoutSplitTests
    {
        private readonly ITestOutputHelper _out;
        public DockLayoutSplitTests(ITestOutputHelper output) => _out = output;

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

        private static string Dump(IDockable d, int depth = 0)
        {
            var sb = new StringBuilder();
            string pad = new(' ', depth * 2);
            string prop = d is IDock dk ? $" prop={dk.Proportion}" : string.Empty;
            string orient = d is IProportionalDock pd ? $" {pd.Orientation}" : string.Empty;
            sb.AppendLine($"{pad}{d.GetType().Name} id={d.Id}{orient}{prop}");
            if (d is IDock dock && dock.VisibleDockables != null)
            {
                foreach (IDockable c in dock.VisibleDockables)
                {
                    sb.Append(Dump(c, depth + 1));
                }
            }
            return sb.ToString();
        }

        [Fact]
        public void OutlinerDockedRightOfDetails_KeepsBothVisibleWithValidProportions()
        {
            var factory = new DockFactory(new DelegatePaneFactory<object>(() => new object()), new DelegatePaneFactory<object>(() => new object()), new object(), new object(), new object(), new object());
            IRootDock root = factory.CreateLayout();
            factory.InitLayout(root);

            ITool outliner = All(root).OfType<ITool>().First(d => d.Id == "Outliner");
            IToolDock detailDock = All(root).OfType<IToolDock>().First(d => d.Id == "DetailDock");

            var manager = new DockManager(new DockService());
            bool ok = manager.ValidateTool(outliner, detailDock, DragAction.Move, DockOperation.Right, bExecute: true);
            Assert.True(ok);

            string tree = Dump(root);
            _out.WriteLine(tree);

            // Outliner の新しい親 ToolDock と Details の ToolDock は同じ横並び ProportionalDock に居る。
            var outlinerDock = (IDock)outliner.Owner!;
            var split = (IProportionalDock)outlinerDock.Owner!;
            Assert.Equal(Orientation.Horizontal, split.Orientation);
            Assert.Contains(detailDock, split.VisibleDockables!);
            Assert.Contains(outlinerDock, split.VisibleDockables!);
            // どちらも「0 固定」にはなっていない(NaN=自動配分 か 正の値)。
            foreach (IDock d in split.VisibleDockables!.OfType<IDock>())
            {
                Assert.True(double.IsNaN(d.Proportion) || d.Proportion > 0.0, $"{d.Id} prop={d.Proportion}");
            }
        }
    }
}
