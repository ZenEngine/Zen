using System;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.Linq;
using System.Windows.Input;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>
    /// AvaloniaMenuFactory の検索欄自動挿入(閾値超過時のみ)と、
    /// 入力時の平坦リスト入れ替えのヘッドレステスト。
    /// </summary>
    public sealed class MenuSearchRowTests
    {
        private sealed class NopCommand : ICommand
        {
            public event EventHandler? CanExecuteChanged { add { } remove { } }
            public bool CanExecute(object? parameter) => true;
            public void Execute(object? parameter) { }
        }

        private static MenuNode Leaf(string label) => new() { Label = label, Command = new NopCommand() };

        private static List<MenuNode> Leaves(int count) =>
            Enumerable.Range(0, count).Select(i => Leaf($"Item {i:00}")).ToList();

        private static TextBox? SearchBoxOf(IEnumerable<Control> items) =>
            (items.FirstOrDefault() as MenuItem)?.Header as TextBox;

        [AvaloniaFact]
        public void UnderThreshold_NoSearchRow()
        {
            IEnumerable<Control> items = AvaloniaMenuFactory.BuildItemsWithSearch(Leaves(MenuSearch.DefaultThreshold));

            Assert.Null(SearchBoxOf(items));
            Assert.Equal(MenuSearch.DefaultThreshold, items.Count());
        }

        [AvaloniaFact]
        public void OverThreshold_InsertsSearchRow_AtTop()
        {
            IEnumerable<Control> source = AvaloniaMenuFactory.BuildItemsWithSearch(Leaves(21));
            // 変更通知つきコレクション = 検索中の入れ替えがメニューへ反映される。
            Assert.IsAssignableFrom<INotifyCollectionChanged>(source);

            List<Control> items = source.ToList();
            Assert.Equal(22, items.Count); // 検索行 + 21 項目
            var row = Assert.IsType<MenuItem>(items[0]);
            Assert.IsType<TextBox>(row.Header);
            Assert.True(row.StaysOpenOnClick); // クリックでメニューが閉じない(Avalonia の罠対策)
        }

        [AvaloniaFact]
        public void Typing_SwapsToFlatMatches_ClearRestores()
        {
            List<MenuNode> nodes = Leaves(21);
            var items = (System.Collections.ObjectModel.ObservableCollection<Control>)
                AvaloniaMenuFactory.BuildItemsWithSearch(nodes);
            TextBox box = SearchBoxOf(items)!;

            box.Text = "Item 07";
            Assert.Equal(2, items.Count); // 検索行 + 一致 1 件
            var match = Assert.IsType<MenuItem>(items[1]);
            Assert.Same(nodes[7].Command, match.Command);

            box.Text = string.Empty; // クリアで通常の階層メニューへ復元
            Assert.Equal(22, items.Count);
        }

        [AvaloniaFact]
        public void Submenu_OverThreshold_GetsOwnSearchRow()
        {
            // 直下 1 項目 + 中身 21 項目のサブメニュー: サブメニュー側にだけ検索行が入る。
            var nodes = new List<MenuNode>
            {
                new() { Label = "Big", Children = Leaves(21) },
            };

            List<Control> top = AvaloniaMenuFactory.BuildItems(nodes);
            var sub = Assert.IsType<MenuItem>(top.Single());
            List<Control> subItems = ((IEnumerable<Control>)sub.ItemsSource!).ToList();

            Assert.NotNull(SearchBoxOf(subItems));
        }

        // ===== 閾値の使用箇所ごとの上書き =====

        [AvaloniaFact]
        public void ThresholdOverride_Zero_InsertsSearchRow_ForSmallList()
        {
            // 閾値 0 = 空でなければ常時表示。既定閾値(20)では小さいリストに出ない。
            Assert.NotNull(SearchBoxOf(AvaloniaMenuFactory.BuildItemsWithSearch(Leaves(3), threshold: 0)));
            Assert.Null(SearchBoxOf(AvaloniaMenuFactory.BuildItemsWithSearch(Leaves(3))));
        }

        /// <summary>
        /// MenuExtensions.SearchThreshold="0" を付けたコントロールのコンテキストメニューは、
        /// 項目が少なくても検索行が出て、開いた直後に検索欄がフォーカスを取り(GotFocus 転送)、
        /// 実タイプ入力でフィルタされる(ContentBrowser の右クリックメニュー相当の経路)。
        /// </summary>
        [AvaloniaFact]
        public void ContextMenu_ThresholdOverrideZero_ShowsSearchRow_FocusAndTyping()
        {
            IMenuService? prevMenus = EditorUI.Menus;
            ICommandRegistry? prevCommands = EditorUI.Commands;
            try
            {
                var commands = new CommandRegistry();
                var menus = new MenuService(commands, new Keymap());
                for (int i = 0; i < 3; i++)
                {
                    string id = $"test.cmd{i}";
                    commands.Register(new CommandDescriptor
                    {
                        Id = id,
                        Title = $"Cmd {i}",
                        Execute = _ => { },
                    });
                    menus.AddItem("Test.SmallCtx", new MenuItemEntry { Id = id, CommandId = id });
                }
                EditorUI.Commands = commands;
                EditorUI.Menus = menus;

                var target = new Border { Width = 100, Height = 100 };
                MenuExtensions.SetSearchThreshold(target, 0); // 常時表示に上書き
                MenuExtensions.SetContextMenuId(target, "Test.SmallCtx");
                var window = new Window { Width = 400, Height = 300, Content = target };
                window.Show();
                Avalonia.Threading.Dispatcher.UIThread.RunJobs();

                try
                {
                    // 実機の右クリックと同じ経路(ContextRequested)。
                    // 注意: ContextMenu.Open() 直呼びは Opening イベントを発火しない。
                    target.RaiseEvent(new ContextRequestedEventArgs());
                    Avalonia.Threading.Dispatcher.UIThread.RunJobs();

                    Assert.True(target.ContextMenu!.IsOpen);
                    var source = (System.Collections.ObjectModel.ObservableCollection<Control>)
                        target.ContextMenu.ItemsSource!;
                    Assert.Equal(4, source.Count); // 検索行 + 3 項目
                    TextBox box = SearchBoxOf(source)!;
                    Assert.True(box.IsFocused); // 開いた直後のフォーカスの取り合いに勝つ

                    window.KeyTextInput("Cmd 1");
                    Avalonia.Threading.Dispatcher.UIThread.RunJobs();

                    Assert.Equal("Cmd 1", box.Text);
                    Assert.Equal(2, source.Count); // 検索行 + 一致 1 件
                }
                finally
                {
                    // 失敗時も popup/window を残さない(後続テストへのリーク防止)。
                    target.ContextMenu?.Close();
                    window.Close();
                    Avalonia.Threading.Dispatcher.UIThread.RunJobs();
                }
            }
            finally
            {
                EditorUI.Menus = prevMenus;
                EditorUI.Commands = prevCommands;
            }
        }

        // ===== 実メニューに載せた経路(フォーカス/タイプ入力)=====

        /// <summary>
        /// メニューバー(Menu+MenuItem 階層)のドロップダウンを開くと検索欄へフォーカスが移り、
        /// 実際のタイプ入力(TextInput 経路)でフィルタされることを検証する。
        /// 回帰: 実機でトップ項目がフォーカスを持ったままになり、検索欄へ一切キーが入らなかった。
        /// </summary>
        [AvaloniaFact]
        public void MenuBar_TypingIntoSearchRow_Filters()
        {
            List<MenuNode> nodes = Leaves(21);
            var source = (System.Collections.ObjectModel.ObservableCollection<Control>)
                AvaloniaMenuFactory.BuildItemsWithSearch(nodes);
            var top = new MenuItem { Header = "Entity", ItemsSource = source };
            var menu = new Menu { ItemsSource = new List<Control> { top } };
            var window = new Window { Width = 600, Height = 400, Content = menu };
            window.Show();
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            // 実機のクリック開時と同様、トップ項目にフォーカスがある状態でドロップダウンを開く。
            top.Focus();
            top.IsSubMenuOpen = true;
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            TextBox box = SearchBoxOf(source)!;
            Assert.True(box.IsFocused); // 検索欄が自動フォーカスを勝ち取る

            window.KeyTextInput("Item 07"); // 実タイプ(フォーカス先へ届く TextInput 経路)
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            Assert.Equal("Item 07", box.Text);
            Assert.Equal(2, source.Count); // 検索行 + 一致 1 件
            window.Close();
        }

        /// <summary>ContextMenu 経路でも同様に、開いたら検索欄へフォーカス+タイプ入力でフィルタされる。</summary>
        [AvaloniaFact]
        public void ContextMenu_TypingIntoSearchRow_Filters()
        {
            List<MenuNode> nodes = Leaves(21);
            var source = (System.Collections.ObjectModel.ObservableCollection<Control>)
                AvaloniaMenuFactory.BuildItemsWithSearch(nodes);
            var target = new Border { Width = 100, Height = 100 };
            var window = new Window { Width = 600, Height = 400, Content = target };
            window.Show();
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            var contextMenu = new ContextMenu { ItemsSource = source };
            contextMenu.Open(target);
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            TextBox box = SearchBoxOf(source)!;
            Assert.True(box.IsFocused);

            window.KeyTextInput("Item 03");
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            Assert.Equal("Item 03", box.Text);
            Assert.Equal(2, source.Count);
            contextMenu.Close();
            window.Close();
        }

        [AvaloniaFact]
        public void FlatMatch_ShowsParentPath_ForNestedItems()
        {
            // ネストした一致には親パス(淡色サフィックス)が付く。
            var nodes = new List<MenuNode>
            {
                new() { Label = "Edit", Children = new[] { Leaf("Undo") } },
            };
            nodes.AddRange(Leaves(21)); // 閾値超過にする

            var items = (System.Collections.ObjectModel.ObservableCollection<Control>)
                AvaloniaMenuFactory.BuildItemsWithSearch(nodes);
            SearchBoxOf(items)!.Text = "undo";

            var match = Assert.IsType<MenuItem>(items[1]);
            var panel = Assert.IsType<StackPanel>(match.Header); // ラベル + "(Edit)" の 2 段組
            Assert.Equal("Undo", ((TextBlock)panel.Children[0]).Text);
            Assert.Equal("(Edit)", ((TextBlock)panel.Children[1]).Text);
        }

        /// <summary>
        /// 検索行はメニュー幅いっぱい(既定テンプレートだと兄弟のショートカット列/サブメニュー矢印列が
        /// SharedSizeGroup で予約され、検索欄の右に空きが残る)。ショートカット付きの兄弟を並べて、
        /// 検索 TextBox が兄弟項目の幅から左右余白(11+11)を引いた幅を占めることを見る。
        /// </summary>
        [AvaloniaFact]
        public void SearchRow_TextBox_FillsFullMenuWidth_EvenWithGestureSiblings()
        {
            IMenuService? prevMenus = EditorUI.Menus;
            ICommandRegistry? prevCommands = EditorUI.Commands;
            try
            {
                var commands = new CommandRegistry();
                var keymap = new Keymap();
                var menus = new MenuService(commands, keymap);
                for (int i = 0; i < 3; i++)
                {
                    string id = $"test.wide{i}";
                    commands.Register(new CommandDescriptor { Id = id, Title = $"A fairly long command title {i}", Execute = _ => { } });
                    menus.AddItem("Test.WideCtx", new MenuItemEntry { Id = id, CommandId = id });
                }
                keymap.Add(new ZenEditor.UI.KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "K"), CommandId = "test.wide0" });
                EditorUI.Commands = commands;
                EditorUI.Menus = menus;
                var target = new Border { Width = 100, Height = 100 };
                MenuExtensions.SetSearchThreshold(target, 0);
                MenuExtensions.SetContextMenuId(target, "Test.WideCtx");
                var window = new Window { Width = 600, Height = 400, Content = target };
                window.Show();
                Avalonia.Threading.Dispatcher.UIThread.RunJobs();
                try
                {
                    target.RaiseEvent(new ContextRequestedEventArgs());
                    Avalonia.Threading.Dispatcher.UIThread.RunJobs();
                    var source = (System.Collections.ObjectModel.ObservableCollection<Control>)target.ContextMenu!.ItemsSource!;
                    var row = (MenuItem)source[0];
                    var sibling = (MenuItem)source[1];
                    row.UpdateLayout();
                    sibling.UpdateLayout();
                    TextBox box = SearchBoxOf(source)!;
                    Assert.True(sibling.Bounds.Width > 0);
                    Assert.InRange(box.Bounds.Width, sibling.Bounds.Width - 22 - 2, sibling.Bounds.Width - 22 + 2);
                }
                finally
                {
                    window.Close();
                }
            }
            finally
            {
                EditorUI.Menus = prevMenus;
                EditorUI.Commands = prevCommands;
            }
        }
    }
}
