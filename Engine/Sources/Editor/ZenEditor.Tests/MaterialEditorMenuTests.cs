using System.Linq;
using Xunit;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.MaterialEditor.Model;
using ZenEditor.MaterialEditor.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>
    /// MaterialEditor の MenuBar が本体 IMenuService / ICommandRegistry に正しく登録され、
    /// メニュー経由のコマンドがグラフ VM を操作することを検証する(UI 非依存)。
    /// </summary>
    public class MaterialEditorMenuTests
    {
        private static (MenuService menus, CommandRegistry commands) Build()
        {
            var commands = new CommandRegistry();
            var menus = new MenuService(commands, new Keymap());
            MaterialEditorMenu.Register(commands, menus);
            return (menus, commands);
        }

        private static CommandContext Ctx(MaterialGraphViewModel graph) =>
            new() { Source = new MaterialEditorCommandContext(graph, null), Services = null! };

        [Fact]
        public void Menu_HasFileEditAdd_TopLevel()
        {
            var (menus, _) = Build();
            var top = menus.Build(MaterialEditorMenu.MenuId, new CommandContext { Services = null! })
                .Where(n => !n.IsSeparator).Select(n => n.Label).ToList();

            Assert.Equal(new[] { "File", "Edit", "Add" }, top);
        }

        [Fact]
        public void AddMenu_ListsEveryCatalogEntry()
        {
            var (menus, _) = Build();
            var add = menus.Build(MaterialEditorMenu.AddMenuId, new CommandContext { Services = null! })
                .Where(n => !n.IsSeparator).Select(n => n.Label).ToList();

            foreach (NodeCatalogEntry entry in NodeCatalog.Entries)
            {
                Assert.Contains(entry.DisplayName, add);
            }
        }

        [Fact]
        public void AddCommand_SpawnsNode_OnTargetGraph()
        {
            var (_, commands) = Build();
            var graph = new MaterialGraphViewModel(new MaterialGraph(), validator: null);
            int before = graph.Nodes.Count;

            NodeCatalogEntry constant = NodeCatalog.Entries.First(e => e.DisplayName == "Constant");
            bool invoked = commands.TryInvoke(MaterialEditorMenu.AddCommandId(constant), Ctx(graph));

            Assert.True(invoked);
            Assert.Equal(before + 1, graph.Nodes.Count);
            Assert.IsType<ConstantNode>(graph.Nodes.Last().Model);
        }

        [Fact]
        public void DeleteCommand_CanExecute_FollowsSelection()
        {
            var (_, commands) = Build();
            var graph = new MaterialGraphViewModel(new MaterialGraph(), validator: null);

            // 何も選択していなければ削除不可。
            Assert.False(commands.CanExecute(MaterialEditorMenu.DeleteCommandId, Ctx(graph)));

            // 削除可能なノードを追加(SpawnNode が自動選択する)。
            graph.SpawnNodeCommand.Execute(NodeCatalog.Entries.First(e => e.DisplayName == "Constant"));
            Assert.True(commands.CanExecute(MaterialEditorMenu.DeleteCommandId, Ctx(graph)));

            commands.TryInvoke(MaterialEditorMenu.DeleteCommandId, Ctx(graph));
            Assert.DoesNotContain(graph.Nodes, n => n.Model is ConstantNode);
        }

        [Fact]
        public void CloseCommand_CanExecute_OnlyWithWindow()
        {
            var (_, commands) = Build();
            var graph = new MaterialGraphViewModel(new MaterialGraph(), validator: null);

            // Window が無い文脈では Close 不可(誤って他ウィンドウを閉じない)。
            Assert.False(commands.CanExecute(MaterialEditorMenu.CloseCommandId, Ctx(graph)));
        }
    }
}
