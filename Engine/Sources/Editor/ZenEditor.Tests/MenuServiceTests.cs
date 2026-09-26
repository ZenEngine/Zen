using System;
using System.Linq;
using Xunit;
using ZenEditor.UI;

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

        // 動的メニュー木: パスの各段がサブメニューになり、下位階層は rootId/フォルダ で解決される。
        // 同じ階層ではサブフォルダ(名前順)→ 葉(与えた順)。静的項目(別セクション)とは区切り線で分かれる。
        [Fact]
        public void Build_DynamicMenuTree_ExpandsPathSegmentsAsSubMenus()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "empty", "Create Empty");
            menus.AddItem("Root", new MenuItemEntry { Id = "empty", CommandId = "empty", Section = "Default" });
            var executed = new System.Collections.Generic.List<string>();
            menus.RegisterDynamicMenuTree("Root", _ => new[]
            {
                new MenuTreeItem { Path = "Rendering/Light/Point Light", Execute = _ => executed.Add("Point") },
                new MenuTreeItem { Path = "Rendering/Camera", Execute = _ => executed.Add("Camera") },
                new MenuTreeItem { Path = "Physics/Rigid Body", Execute = _ => executed.Add("Rigid") },
                new MenuTreeItem { Path = "Transform", Execute = _ => executed.Add("Transform") },
            }, section: "Create");

            var root = menus.Build("Root", Ctx());
            Assert.Equal(new[] { "Create Empty", "", "Physics", "Rendering", "Transform" },
                root.Select(n => n.IsSeparator ? "" : n.Label));

            MenuNode rendering = root[3];
            Assert.Equal(new[] { "Light", "Camera" }, rendering.Children.Select(n => n.Label)); // フォルダ → 葉
            MenuNode light = rendering.Children[0];
            Assert.Equal(new[] { "Point Light" }, light.Children.Select(n => n.Label));

            light.Children[0].Command!.Execute(null);
            root[4].Command!.Execute(null);
            Assert.Equal(new[] { "Point", "Transform" }, executed);

            // 下位階層 ID を直接 Build しても同じ木として解決される(AvaloniaMenuFactory の再帰と同じ経路)。
            Assert.Equal(new[] { "Point Light" }, menus.Build("Root/Rendering/Light", Ctx()).Select(n => n.Label));
        }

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

        // セクション見出し(UE と同じく区切り線の位置にカテゴリ名): 見出しのあるセクションは先頭でも見出しを出し、
        // 見出しの無いセクションは従来どおりの区切り線。他の貢献が同じセクションへ足した項目も同じ見出しの下に入る。
        [Fact]
        public void Build_SectionTitle_ReplacesTheSeparator_EvenForTheFirstSection()
        {
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "cut", "Cut");
            Cmd(commands, "paste", "Paste");
            Cmd(commands, "hide", "Hide");
            Cmd(commands, "plugin", "Plugin Action");
            menus.Menu("Ctx").Section("Edit").Title("Edit").Add("cut");
            menus.Menu("Ctx").Section("Visibility").Title("Visibility").Add("hide");
            menus.Menu("Ctx").Section("Plugins").Add("plugin"); // 見出しなし
            menus.Menu("Ctx").Section("Edit").Add("paste");       // 別の貢献が同じセクションへ

            var nodes = menus.Build("Ctx", Ctx());

            Assert.Equal(new[] { "[Edit]", "Cut", "Paste", "[Visibility]", "Hide", "---", "Plugin Action" },
                nodes.Select(n => n.IsSectionHeader ? $"[{n.Label}]" : n.IsSeparator ? "---" : n.Label));
            Assert.Equal(4, MenuSearch.CountItems(nodes)); // 見出しは項目に数えない
            Assert.Empty(MenuSearch.Filter(nodes, "Edit")); // 見出しは検索に当たらない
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

        [Fact]
        public void MainMenu_TopLevelOrder_FollowsTheConvention_WithHelpLast()
        {
            // 慣例: File → Edit → Viewport → Tools → Window → Help。Tools はプラグインが後から
            // Section("Tools") で足すので、**セクションの分け方**で順番が決まる(セクションは最小 order 順)。
            // Window/Help を Core と同じセクションに入れると Core の最小 order で Tools の**前**に出てしまう。
            var (menus, commands, _) = NewMenus();
            Cmd(commands, "x", "X");

            menus.Menu(MenuIds.MainMenu).Section("Core")
                .AddSubMenu("File", "MainMenu/File", "File")
                .AddSubMenu("Edit", "MainMenu/Edit", "Edit")
                .AddSubMenu("Viewport", "MainMenu/Viewport", "Viewport");
            menus.Menu(MenuIds.MainMenu).Section("Window")
                .AddSubMenu("Window", "MainMenu/Window", "Window", order: 600);
            menus.Menu(MenuIds.MainMenu).Section("Help")
                .AddSubMenu("Help", "MainMenu/Help", "Help", order: 900);
            // プラグイン側(登録順は後。並びは order とセクションだけで決まること)。
            menus.Menu(MenuIds.MainMenu).Section("Tools")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            foreach (string id in new[] { "MainMenu/File", "MainMenu/Edit", "MainMenu/Viewport",
                "MainMenu/Tools", "MainMenu/Window", "MainMenu/Help" })
            {
                menus.Menu(id).Section("S").Add("x");
            }

            // セクション間には区切りが入る。メニューバー(横並び)では描かない = MainWindow.BuildMenu と同じ扱い。
            string[] labels = menus.Build(MenuIds.MainMenu, Ctx())
                .Where(n => !n.IsSeparator).Select(n => n.Label).ToArray();

            Assert.Equal(new[] { "File", "Edit", "Viewport", "Tools", "Window", "Help" }, labels);
        }
    }
}
