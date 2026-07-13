using System;
using System.Linq;
using Xunit;
using ZenEditor.Extensibility;

namespace ZenEditor.Tests
{
    public class MenuServiceTests
    {
        private static CommandContext Ctx(params object[] selection) =>
            new() { Selection = selection };

        /// <summary>commandId 参照モデル用に、レジストリ + keymap を備えた MenuService を組む。</summary>
        private static (MenuService Menus, CommandRegistry Commands, Keymap Keymap) NewMenus()
        {
            var commands = new CommandRegistry();
            var keymap = new Keymap();
            return (new MenuService(commands, keymap), commands, keymap);
        }

        private static void Cmd(CommandRegistry commands, string id, string title,
            Action<CommandContext>? execute = null, Func<CommandContext, bool>? canExecute = null) =>
            commands.Register(new CommandDescriptor
            {
                Id = id,
                Title = title,
                Execute = execute ?? (_ => { }),
                CanExecute = canExecute,
            });

        [Fact]
        public void Build_UsesCommandTitle_AsLabel()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "a", "Alpha");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a" });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("Alpha", nodes[0].Label);
        }

        [Fact]
        public void Build_EntryLabel_OverridesCommandTitle()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "a", "Alpha");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a", Label = "Override" });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal("Override", nodes[0].Label);
        }

        [Fact]
        public void Build_InsertsSeparator_BetweenSections()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "a", "A");
            Cmd(commands, "b", "B");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a", Section = "S1", Order = 0 });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", CommandId = "b", Section = "S2", Order = 10 });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal(3, nodes.Count);
            Assert.Equal("A", nodes[0].Label);
            Assert.True(nodes[1].IsSeparator);
            Assert.Equal("B", nodes[2].Label);
        }

        [Fact]
        public void Build_RespectsOrder_WithinSection()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "a", "A");
            Cmd(commands, "b", "B");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", CommandId = "b", Order = 10 });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a", Order = 0 });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal(new[] { "A", "B" }, nodes.Select(n => n.Label).ToArray());
        }

        [Fact]
        public void Build_FiltersInvisibleItems()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "a", "Visible");
            Cmd(commands, "b", "Hidden");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a" });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", CommandId = "b", IsVisible = _ => false });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("Visible", nodes[0].Label);
        }

        [Fact]
        public void Build_CommandCanExecute_ControlsIsEnabled()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "rename", "Rename", canExecute: c => c.Selection.Count == 1);
            menus.AddItem(MenuIds.OutlinerContextMenu, new MenuItemEntry { Id = "rename", CommandId = "rename" });

            var disabled = menus.Build(MenuIds.OutlinerContextMenu, Ctx());
            var enabled = menus.Build(MenuIds.OutlinerContextMenu, Ctx(new object()));

            Assert.False(disabled[0].IsEnabled);
            Assert.True(enabled[0].IsEnabled);
        }

        [Fact]
        public void Build_ShowsPrimaryChord_AsInputGesture()
        {
            var (menus, commands, keymap) = NewMenus();
            Cmd(commands, "save", "Save");
            keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "S"), CommandId = "save" });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "save", CommandId = "save" });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal(new KeyChord(ModKeys.Ctrl, "S"), nodes[0].InputGesture);
        }

        [Fact]
        public void Build_ResolvesSubMenu_Recursively()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "exit", "Exit");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "file", Label = "File", SubMenuId = "MainMenu/File" });
            menus.AddItem("MainMenu/File", new MenuItemEntry { Id = "exit", CommandId = "exit" });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("File", nodes[0].Label);
            Assert.Single(nodes[0].Children);
            Assert.Equal("Exit", nodes[0].Children[0].Label);
        }

        [Fact]
        public void MenuNodeCommand_InvokesRegistry_WithContext()
        {
            var (menus, commands, _) = NewMenus();
            CommandContext? captured = null;
            Cmd(commands, "a", "A", execute: c => captured = c);
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a" });

            var ctx = Ctx(new object());
            var nodes = menus.Build(MenuIds.MainMenu, ctx);
            nodes[0].Command!.Execute(null);

            Assert.Same(ctx, captured);
        }

        [Fact]
        public void MenuBuilder_PlacesItems_InSectionAndDeclarationOrder()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "launch", "Launch");
            Cmd(commands, "stop", "Stop");
            Cmd(commands, "create", "Create");

            menus.Menu(MenuIds.MainMenu)
                .Section("Run")
                    .Add("launch")
                    .Add("stop")
                .Section("Ipc")
                    .Add("create");

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            // Run(2 件) → 区切り → Ipc(1 件)。コマンド id が既定の entry id/Title になる。
            Assert.Equal(new[] { "Launch", "Stop", null, "Create" },
                nodes.Select(n => n.IsSeparator ? null : n.Label).ToArray());
        }

        [Fact]
        public void MenuBuilder_SubMenu_SetsLabelAndChildren()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "exit", "Exit");

            menus.Menu(MenuIds.MainMenu).Section("Core").AddSubMenu("file", "MainMenu/File", "File");
            menus.Menu("MainMenu/File").Section("Exit").Add("exit");

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("File", nodes[0].Label);
            Assert.Equal("Exit", nodes[0].Children[0].Label);
        }

        [Fact]
        public void AddItem_SameId_OverwritesInsteadOfDuplicating()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "x", "X");

            // 複数の貢献が同じサブメニュー入口(例: Tools)を宣言しても 1 項目に潰れる。
            menus.Menu(MenuIds.MainMenu).Section("Tools").AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            menus.Menu(MenuIds.MainMenu).Section("Tools").AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            menus.Menu(MenuIds.MainMenu).Section("Tools").AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            menus.Menu("MainMenu/Tools").Section("S").Add("x");

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Single(nodes);
            Assert.Equal("Tools", nodes[0].Label);
            Assert.Equal("X", nodes[0].Children[0].Label);
        }

        [Fact]
        public void AddItem_SameId_KeepsFirstPlacement()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "a", "A");
            Cmd(commands, "b", "B");
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a", Section = "S1", Order = 0 });
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "b", CommandId = "b", Section = "S1", Order = 10 });
            // 再宣言の Section/Order は無視され、最初の配置(先頭)に留まる。
            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a", Section = "S1", Order = 99 });

            var nodes = menus.Build(MenuIds.MainMenu, Ctx());

            Assert.Equal(new[] { "A", "B" }, nodes.Select(n => n.Label).ToArray());
        }

        [Fact]
        public void Changed_FiresOnAddItem()
        {
            var (menus, _, _) = NewMenus();
            int count = 0;
            menus.Changed += () => count++;

            menus.AddItem(MenuIds.MainMenu, new MenuItemEntry { Id = "a", CommandId = "a" });

            Assert.Equal(1, count);
        }
    }
}
