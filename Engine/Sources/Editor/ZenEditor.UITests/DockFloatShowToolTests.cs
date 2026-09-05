using System.Linq;
using Avalonia.Headless.XUnit;
using Dock.Model.Controls;
using Dock.Model.Core;
using Xunit;
using ZenEditor.App.Docking;
using ZenEditor.UI.Panes;

namespace ZenEditor.UITests
{
    /// <summary>浮き窓(HostWindow 生成が要る)からの再ドック。Window メニュー ShowTool の経路。</summary>
    public class DockFloatShowToolTests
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

        [AvaloniaFact]
        public void Float_ThenShowTool_ReDocksIntoMainAndRemovesWindow()
        {
            var (factory, root, outliner) = Setup();

            factory.FloatDockable(outliner);
            Assert.DoesNotContain(outliner, All(root));
            Assert.NotNull(root.Windows);
            Assert.Single(root.Windows!);

            factory.ShowTool("Outliner");
            Assert.Contains(outliner, All(root));
            Assert.Empty(root.Windows!);
        }

        [AvaloniaFact]
        public void ShowTool_WhenHomeDockCollapsed_CreatesNewDockInMainLayout()
        {
            var (factory, root, outliner) = Setup();
            // 浮かせると LeftDock は空になり collapse で消える → ShowTool は左に新しい dock を割って戻す。
            factory.FloatDockable(outliner);
            Assert.DoesNotContain(All(root).OfType<IToolDock>(), d => d.Id == "LeftDock");

            factory.ShowTool("Outliner");
            IDock owner = (IDock)outliner.Owner!;
            Assert.Equal("LeftDock", owner.Id);
            Assert.Contains(owner, All(root));
        }
    }
}
