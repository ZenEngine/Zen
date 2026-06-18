using System.Linq;
using Xunit;
using ZenEditor.Extensibility;

namespace ZenEditor.Tests
{
    public class MenuServiceTests
    {
        private static MenuContext Ctx(params object[] selection) =>
            new() { Selection = selection, Services = null! };

        [Fact]
        public void AddItem_Then_Build_ReturnsItem()
        {
            var menus = new MenuService();
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", Label = "Alpha" });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("Alpha", nodes[0].Label);
        }

        [Fact]
        public void Build_InsertsSeparator_BetweenSections()
        {
            var menus = new MenuService();
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", Label = "A", Section = "S1", Order = 0 });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", Label = "B", Section = "S2", Order = 10 });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal(3, nodes.Count);
            Assert.Equal("A", nodes[0].Label);
            Assert.True(nodes[1].IsSeparator);
            Assert.Equal("B", nodes[2].Label);
        }

        [Fact]
        public void Build_RespectsOrder_WithinSection()
        {
            var menus = new MenuService();
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", Label = "B", Order = 10 });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", Label = "A", Order = 0 });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal(new[] { "A", "B" }, nodes.Select(n => n.Label).ToArray());
        }

        [Fact]
        public void Build_FiltersInvisibleItems()
        {
            var menus = new MenuService();
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", Label = "Visible" });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", Label = "Hidden", IsVisible = _ => false });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("Visible", nodes[0].Label);
        }

        [Fact]
        public void Build_CanExecute_ControlsIsEnabled()
        {
            var menus = new MenuService();
            menus.AddItem(MenuIds.OutlinerContextMenu, new MenuItemEntry
            {
                Id = "rename",
                Label = "Rename",
                CanExecute = c => c.Selection.Count == 1,
                Execute = _ => { },
            });

            var disabled = menus.Build(MenuIds.OutlinerContextMenu, Ctx());
            var enabled = menus.Build(MenuIds.OutlinerContextMenu, Ctx(new object()));

            Assert.False(disabled[0].IsEnabled);
            Assert.True(enabled[0].IsEnabled);
        }

        [Fact]
        public void Build_ResolvesSubMenu_Recursively()
        {
            var menus = new MenuService();
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "file", Label = "File", SubMenuId = "MainMenu/File" });
            menus.AddItem("MainMenu/File", new MenuItemEntry { Id = "exit", Label = "Exit", Execute = _ => { } });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("File", nodes[0].Label);
            Assert.Single(nodes[0].Children);
            Assert.Equal("Exit", nodes[0].Children[0].Label);
        }

        [Fact]
        public void Execute_InvokesActionWithContext()
        {
            var menus = new MenuService();
            MenuContext? captured = null;
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", Label = "A", Execute = c => captured = c });

            var ctx = Ctx(new object());
            var nodes = menus.Build(MenuIds.MainMenu, ctx);
            nodes[0].Command!.Execute(null);

            Assert.Same(ctx, captured);
        }

        [Fact]
        public void Changed_FiresOnAddItem()
        {
            var menus = new MenuService();
            int count = 0;
            menus.Changed += () => count++;

            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", Label = "A" });

            Assert.Equal(1, count);
        }
    }
}
