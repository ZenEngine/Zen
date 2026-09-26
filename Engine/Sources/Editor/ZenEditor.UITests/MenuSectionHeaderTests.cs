using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>セクション見出しは区切りのまま(押せない・メニュー項目として包まれない)で、カテゴリ名を出す。</summary>
    public sealed class MenuSectionHeaderTests
    {
        [AvaloniaFact]
        public void Factory_TurnsTitledSeparatorsIntoHeaders_AndPlainOnesStaySeparators()
        {
            var nodes = new List<MenuNode>
            {
                MenuNode.SectionHeader("Edit"),
                new() { Label = "Cut" },
                MenuNode.Separator,
                new() { Label = "Hide" },
            };
            List<Control> items = AvaloniaMenuFactory.BuildItems(nodes);

            MenuSectionHeader header = Assert.IsType<MenuSectionHeader>(items[0]);
            Assert.Equal("Edit", header.Title);
            Assert.False(header.Focusable);
            Assert.IsType<MenuItem>(items[1]);
            Assert.IsType<Separator>(items[2]);
            Assert.IsNotType<MenuSectionHeader>(items[2]);
        }

        [AvaloniaFact]
        public void InAnOpenContextMenu_TheHeaderIsNotWrappedAsAnItem_AndShowsItsTitle()
        {
            var target = new Border { Width = 200, Height = 100 };
            var window = new Window { Content = target, Width = 400, Height = 300 };
            window.Show();
            var menu = new ContextMenu
            {
                ItemsSource = AvaloniaMenuFactory.BuildItems(new List<MenuNode>
                {
                    MenuNode.SectionHeader("Edit"),
                    new() { Label = "Cut" },
                }),
            };
            target.ContextMenu = menu;
            menu.Open(target);

            MenuSectionHeader header = menu.GetVisualDescendants().OfType<MenuSectionHeader>().Single();
            Assert.Null(header.FindAncestorOfType<MenuItem>()); // 項目(ホバー・選択される行)にならない
            Assert.Contains(header.GetVisualDescendants().OfType<TextBlock>(), t => t.Text == "Edit");
            Assert.Single(menu.GetVisualDescendants().OfType<MenuItem>()); // Cut だけ
            menu.Close();
        }
    }
}
