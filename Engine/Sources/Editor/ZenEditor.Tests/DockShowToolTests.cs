using System.Linq;
using Dock.Model.Controls;
using Dock.Model.Core;
using Xunit;
using ZenEditor.App.Docking;
using ZenEditor.UI.Panes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// パネルの「閉じる=隠す」「Window メニューで復帰」(モデル層)。浮き窓系は UITests DockFloatShowToolTests。
    /// </summary>
    public class DockShowToolTests
    {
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

        private static (DockFactory Factory, IRootDock Root, ITool Outliner) Setup()
        {
            var factory = new DockFactory(new DelegatePaneFactory<object>(() => new object()), new DelegatePaneFactory<object>(() => new object()), new object(), new object(), new object(), new object());
            IRootDock root = factory.CreateLayout();
            factory.InitLayout(root);
            ITool outliner = All(root).OfType<ITool>().First(t => t.Id == "Outliner");
            return (factory, root, outliner);
        }

        [Fact]
        public void Close_HidesTool_ShowTool_RestoresToHomeDock()
        {
            var (factory, root, outliner) = Setup();
            Assert.True(outliner.CanClose);

            factory.CloseDockable(outliner);
            Assert.DoesNotContain(outliner, All(root));
            Assert.Contains(outliner, root.HiddenDockables!);

            factory.ShowTool("Outliner");
            Assert.Contains(outliner, All(root));
            Assert.DoesNotContain(outliner, root.HiddenDockables!);
            Assert.Equal("LeftDock", ((IDock)outliner.Owner!).Id);
        }
    }
}
