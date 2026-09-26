using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.UI;
using ZenEditor.UiLayoutEditor.Integration;
using ZenEditor.UiLayoutEditor.Model;
using ZenEditor.UiLayoutEditor.TestSupport;
using ZenEditor.UiLayoutEditor.ViewModels;
using ZenEditor.UiLayoutEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// UI レイアウトエディタ(パレット / 階層 / 詳細)をヘッドレス窓に載せ、パレットからの追加・階層の同期・
    /// 親に応じた Slot 欄・Undo の結線を検証する。構造編集そのものは Tests/UiLayout/UiLayoutDocumentTests。
    /// </summary>
    public sealed class UiLayoutEditorViewTests
    {
        private static (UiLayoutEditorViewModel Vm, UiLayoutEditorView View, UiLayoutAsset Asset) Mount()
        {
            (UiLayoutEditorViewModel vm, UiLayoutEditorView view, UiLayoutAsset asset, _) = MountInWindow();
            return (vm, view, asset);
        }

        private static (UiLayoutEditorViewModel Vm, UiLayoutEditorView View, UiLayoutAsset Asset, Window Window) MountInWindow()
        {
            var asset = new UiLayoutAsset { Markup = UiLayoutTestFixture.EmptyOverlayMarkup };
            var vm = new UiLayoutEditorViewModel(
                asset, UiLayoutTestFixture.Registry(), UiLayoutTestFixture.Catalog(), virtualPath: "/Game/UI/Hud");
            var view = new UiLayoutEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1200, Height = 700 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, asset, window);
        }

        private static (MenuService Menus, CommandRegistry Commands) WidgetMenu()
        {
            var commands = new CommandRegistry();
            var keymap = new Keymap();
            var menus = new MenuService(commands, keymap);
            UiLayoutEditorContribution.RegisterWidgetCommands(commands, keymap, menus);
            return (menus, commands);
        }

        private static List<string> PropertyPaths(UiLayoutEditorViewModel vm) =>
            vm.Details.Rows.Where(r => r.Handle != null).Select(r => r.Handle!.Path).ToList();

        [AvaloniaFact]
        public void Palette_ListsOnlyPaletteWidgets_GroupedInRegistrationOrder_AndSearchFilters()
        {
            (UiLayoutEditorViewModel vm, _, _) = Mount();

            Assert.Equal(new[] { "Layout", "Common" }, vm.PaletteCategories.Select(c => c.Name));
            Assert.Equal(new[] { "Grid", "Overlay", "Scroll Box", "Stack Panel" },
                vm.PaletteCategories[0].Items.Select(i => i.DisplayName));
            Assert.DoesNotContain(vm.PaletteCategories.SelectMany(c => c.Items), i => i.TypeName == "UiMenuItem");

            vm.PaletteSearch = "grid";
            UiPaletteItem only = Assert.Single(Assert.Single(vm.PaletteCategories).Items);
            Assert.Equal("UiGrid", only.TypeName);

            vm.PaletteSearch = string.Empty;
            Assert.Equal(2, vm.PaletteCategories.Count);
            Assert.Equal("Hud", vm.TabTitle);
        }

        [AvaloniaFact]
        public void AddFromPalette_InsertsUnderSelection_SelectsIt_WritesMarkup_AndUndoRemovesIt()
        {
            (UiLayoutEditorViewModel vm, UiLayoutEditorView view, UiLayoutAsset asset) = Mount();
            UiWidgetNode root = vm.Roots[0];

            UiWidgetNode stack = vm.AddFromPalette("UiStackPanel")!;
            Assert.Same(root, stack.Parent);
            Assert.Same(stack, vm.SelectedNode);
            Assert.Same(stack, vm.Source.RowSelection!.SelectedItem); // 階層パネルの選択も追従
            Assert.Contains("UiStackPanel", asset.Markup);
            Assert.True(vm.IsDirty);

            UiWidgetNode text = vm.AddFromPalette("UiTextBlock")!;
            Assert.Same(stack, text.Parent); // 選択(StackPanel)の子へ
            UiWidgetNode next = vm.AddFromPalette("UiTextBlock")!;
            Assert.Same(stack, next.Parent); // テキストは子を持てない → 直後の兄弟
            Assert.Equal(1, next.IndexInParent);

            vm.UndoEditCommand.Execute(null);
            vm.UndoEditCommand.Execute(null);
            Assert.Empty(stack.Children);
            Assert.Same(stack, vm.SelectedNode); // Undo された挿入の親へ選択が戻る
            Assert.DoesNotContain("UiTextBlock", asset.Markup);

            Assert.Same(vm.Source, view.FindControl<TreeDataGrid>("Hierarchy")!.Source);
        }

        [AvaloniaFact]
        public void SlotRows_ShowOnlyWhatTheParentArrangesWith()
        {
            (UiLayoutEditorViewModel vm, _, _) = Mount();

            // ルート: 親が無い = Slot 欄そのものを出さない。
            Assert.DoesNotContain(PropertyPaths(vm), p => p.StartsWith("_layoutParams"));
            Assert.Contains("_semanticName", PropertyPaths(vm));

            UiWidgetNode grid = vm.AddFromPalette("UiGrid")!;
            List<string> inOverlay = PropertyPaths(vm);
            Assert.Contains("_layoutParams.anchors", inOverlay);
            Assert.DoesNotContain("_layoutParams.gridRow", inOverlay);
            Assert.Contains(vm.Details.Rows, r => r.IsCategory && r.Header == "Slot (UiOverlay)");

            vm.AddFromPalette("UiTextBlock");
            List<string> inGrid = PropertyPaths(vm);
            Assert.Contains("_layoutParams.gridRow", inGrid);
            Assert.Contains("_layoutParams.crossAlignment", inGrid);
            Assert.DoesNotContain("_layoutParams.anchors", inGrid);
            Assert.DoesNotContain("_layoutParams.dock", inGrid);
            Assert.Contains(vm.Details.Rows, r => r.IsCategory && r.Header == "Slot (UiGrid)");

            // ScrollBox は子の配置パラメータを読まない = 行ごと消える。
            vm.SelectedNode = vm.Roots[0];
            UiWidgetNode scroll = vm.AddFromPalette("UiScrollBox")!;
            vm.AddFromPalette("UiTextBlock");
            Assert.Same(scroll, vm.SelectedNode!.Parent);
            Assert.DoesNotContain(PropertyPaths(vm), p => p.StartsWith("_layoutParams"));
        }

        [AvaloniaFact]
        public void ButtonContentSlot_ShowsMarginAndAlignment_NotAnchors()
        {
            // ボタンの中身の配置は「中身の margin + 左右 / 上下の揃え」(アンカーは使わない)。
            (UiLayoutEditorViewModel vm, _, _) = Mount();
            vm.AddFromPalette("UiButton");
            vm.AddFromPalette("UiTextBlock");
            List<string> paths = PropertyPaths(vm);
            Assert.Contains("_layoutParams.margin", paths);
            Assert.Contains("_layoutParams.horizontalAlignment", paths);
            Assert.Contains("_layoutParams.verticalAlignment", paths);
            Assert.DoesNotContain("_layoutParams.anchors", paths);
            Assert.DoesNotContain("_layoutParams.anchorOffset", paths);
            Assert.Contains(vm.Details.Rows, r => r.IsCategory && r.Header == "Slot (UiButton)");

            // 中身は 1 つ: 2 つ目はボタンの中へは置けない(直後の兄弟へ回る)。
            UiWidgetNode button = vm.SelectedNode!.Parent!;
            vm.SelectedNode = button;
            UiWidgetNode second = vm.AddFromPalette("UiTextBlock")!;
            Assert.NotSame(button, second.Parent);
            Assert.Single(button.Children);
        }

        [AvaloniaFact]
        public void MovingTheSelectedWidget_RefreshesItsSlotRowsForTheNewParent()
        {
            (UiLayoutEditorViewModel vm, _, _) = Mount();
            UiWidgetNode grid = vm.AddFromPalette("UiGrid")!;
            vm.SelectedNode = vm.Roots[0];
            UiWidgetNode text = vm.AddFromPalette("UiTextBlock")!;
            Assert.Contains("_layoutParams.anchors", PropertyPaths(vm));

            Assert.True(vm.CanMoveTo(text, grid, UiDropPosition.Inside));
            Assert.True(vm.MoveTo(text, grid, UiDropPosition.Inside));
            Assert.Same(text, vm.SelectedNode);
            Assert.Contains("_layoutParams.gridRow", PropertyPaths(vm));

            vm.UndoEditCommand.Execute(null);
            Assert.Same(vm.Roots[0], text.Parent);
            Assert.Contains("_layoutParams.anchors", PropertyPaths(vm));
        }

        [AvaloniaFact]
        public void PropertyEdits_ShareTheTabHistory_WithStructureEdits()
        {
            (UiLayoutEditorViewModel vm, _, UiLayoutAsset asset) = Mount();
            UiWidgetNode text = vm.AddFromPalette("UiTextBlock")!;
            PropertyHandle name = vm.Details.Rows.First(r => r.Handle?.Path == "_semanticName").Handle!;

            name.Set(new ZenEditor.Reflection.ScalarValue("Title"));
            Assert.Equal("Title", text.DisplayName);
            Assert.Contains("Title", asset.Markup);

            vm.UndoEditCommand.Execute(null); // 名前の変更
            Assert.Equal("UiTextBlock", text.DisplayName);
            Assert.DoesNotContain("Title", asset.Markup);
            vm.UndoEditCommand.Execute(null); // 追加
            Assert.Empty(vm.Roots[0].Children);
            vm.RedoEditCommand.Execute(null);
            vm.RedoEditCommand.Execute(null);
            Assert.Same(text, Assert.Single(vm.Roots[0].Children));
            Assert.Equal("Title", text.DisplayName);
        }

        [AvaloniaFact]
        public void SelectedPath_IsTheChildIndexPath_AndPreviewPicksSelectByIt()
        {
            // ランタイムはマークアップの children の並びで同じノードを引く(UiAuthoringPath)。パスの形はそれと同じ。
            (UiLayoutEditorViewModel vm, UiLayoutEditorView view, _) = Mount();
            Assert.Equal(string.Empty, vm.SelectedPath); // ルート
            UiWidgetNode stack = vm.AddFromPalette("UiStackPanel")!;
            vm.AddFromPalette("UiTextBlock");
            UiWidgetNode second = vm.AddFromPalette("UiTextBlock")!;
            Assert.Equal("0/1", vm.SelectedPath);

            Assert.True(vm.SelectByPath("0"));
            Assert.Same(stack, vm.SelectedNode);
            Assert.True(vm.SelectByPath("0/1"));
            Assert.Same(second, vm.SelectedNode);
            Assert.False(vm.SelectByPath("0/5"));
            Assert.False(vm.SelectByPath("x"));
            Assert.Same(second, vm.SelectedNode); // 解決できないパスは選択を変えない
            Assert.True(vm.SelectByPath(string.Empty));
            Assert.Same(vm.Roots[0], vm.SelectedNode);

            Assert.NotNull(view.PreviewViewportHost);
        }

        [AvaloniaFact]
        public void PreviewResolution_DefaultsTo1080p_AndTheComboBoxDrivesIt()
        {
            // 決めた解像度はペインの大きさと無関係(プレビューはこの大きさで並べて枠に収める)。
            (UiLayoutEditorViewModel vm, UiLayoutEditorView view, UiLayoutAsset asset) = Mount();
            Assert.Equal((1920u, 1080u), (vm.PreviewResolution.Width, vm.PreviewResolution.Height));
            string markup = asset.Markup;

            ComboBox combo = view.FindControl<ComboBox>("PreviewResolution")!;
            Assert.Same(vm.PreviewResolution, combo.SelectedItem);
            combo.SelectedItem = vm.PreviewResolutions.Single(r => r.Height > r.Width);
            Assert.Equal((1080u, 1920u), (vm.PreviewResolution.Width, vm.PreviewResolution.Height));
            Assert.Equal(markup, asset.Markup); // 見る側の設定 = アセットは変えない
            Assert.False(vm.IsDirty);
        }

        [AvaloniaFact]
        public void WidgetContextMenu_ListsEditAndOrder_EnabledBySelection_AndRunsOnTheEditor()
        {
            (UiLayoutEditorViewModel vm, UiLayoutEditorView view, _) = Mount();
            (MenuService menus, CommandRegistry commands) = WidgetMenu();
            CommandContext Ctx() => new() { Source = vm };

            // 階層とプレビューは同じメニューを開く。
            Assert.Equal(UiLayoutEditorMenuIds.WidgetContextMenu,
                MenuExtensions.GetContextMenuId(view.FindControl<TreeDataGrid>("Hierarchy")!));
            Assert.Equal(UiLayoutEditorMenuIds.WidgetContextMenu, MenuExtensions.GetContextMenuId(view.PreviewViewportHost!));

            IReadOnlyList<MenuNode> rootMenu = menus.Build(UiLayoutEditorMenuIds.WidgetContextMenu, Ctx());
            List<MenuNode> items = rootMenu.Where(n => !n.IsSeparator).ToList();
            Assert.Equal(new[] { "Duplicate", "Delete", "Move Up", "Move Down" }, items.Select(n => n.Label));
            Assert.Equal(new[] { "Edit", "Order" }, rootMenu.Where(n => n.IsSectionHeader).Select(n => n.Label)); // 見出し付き
            Assert.All(items, n => Assert.False(n.IsEnabled)); // ルート選択 = 消せない・動かせない
            Assert.Equal(new KeyChord(ModKeys.Ctrl, "D"), items[0].InputGesture);

            UiWidgetNode first = vm.AddFromPalette("UiButton")!;
            vm.SelectedNode = vm.Roots[0];
            UiWidgetNode second = vm.AddFromPalette("UiTextBlock")!;
            Assert.All(menus.Build(UiLayoutEditorMenuIds.WidgetContextMenu, Ctx()).Where(n => !n.IsSeparator),
                n => Assert.True(n.IsEnabled));

            Assert.True(commands.TryInvoke("UiLayout.MoveUp", Ctx()));
            Assert.Equal(0, second.IndexInParent);
            Assert.True(commands.TryInvoke("UiLayout.Delete", Ctx()));
            Assert.Same(first, Assert.Single(vm.Roots[0].Children));
            Assert.False(commands.TryInvoke("UiLayout.Delete", new CommandContext { Source = new object() })); // 別の文脈には効かない
        }

        /// <summary>メニューの対象 = 右クリックした行(TreeDataGrid が右押下でも行を選ぶ。その挙動に依存しているので固定する)。</summary>
        [AvaloniaFact]
        public void RightPressOnAHierarchyRow_SelectsIt_BeforeTheMenuOpens()
        {
            // 階層の行を実体化させる(テスト用アプリは Fluent だけ。TreeDataGrid のテンプレートはエディタ本体の App が足している)。
            var treeTheme = new Avalonia.Markup.Xaml.Styling.StyleInclude(new System.Uri("avares://ZenEditor.UITests/"))
            {
                Source = new System.Uri("avares://Avalonia.Controls.TreeDataGrid/Themes/Fluent.axaml"),
            };
            Application.Current!.Styles.Add(treeTheme);
            try
            {
                RightPressSelectsRow();
            }
            finally
            {
                Application.Current.Styles.Remove(treeTheme);
            }
        }

        private static void RightPressSelectsRow()
        {
            (UiLayoutEditorViewModel vm, UiLayoutEditorView view, _, Window window) = MountInWindow();
            UiWidgetNode button = vm.AddFromPalette("UiButton")!;
            vm.SelectedNode = vm.Roots[0];
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();

            List<TreeDataGridRow> rows = view.FindControl<TreeDataGrid>("Hierarchy")!.GetVisualDescendants()
                .OfType<TreeDataGridRow>().ToList();
            TreeDataGridRow row = rows.Single(r => ReferenceEquals(r.Model, button));
            Point center = row.TranslatePoint(new Point(row.Bounds.Width / 2, row.Bounds.Height / 2), window)!.Value;
            window.MouseDown(center, MouseButton.Right);
            window.MouseUp(center, MouseButton.Right);

            Assert.Same(button, vm.SelectedNode);
        }

        /// <summary>
        /// 文字列欄は Enter で確定する(フォーカスを外すまで待たない = プレビューへすぐ届く)。続く LostFocus で二重に
        /// 書かないので Undo は 1 回で戻る。Esc は入力を捨てる。
        /// </summary>
        [AvaloniaFact]
        public void TextProperty_CommitsOnEnter_OnceForUndo_AndEscapeDiscards()
        {
            (UiLayoutEditorViewModel vm, _, UiLayoutAsset asset, Window window) = MountInWindow();
            UiWidgetNode text = vm.AddFromPalette("UiTextBlock")!;
            window.UpdateLayout();
            TextBox box = Assert.IsType<TextBox>(vm.Details.Rows.First(r => r.Handle?.Path == "_text").Editor);
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();
            Assert.Same(window, TopLevel.GetTopLevel(box)); // 詳細パネルに載っている本物の欄に打つ
            TopLevel top = window;

            box.Focus();
            box.SelectAll();
            ((Window)top).KeyTextInput("Title");
            Assert.DoesNotContain("Title", asset.Markup); // 打っている間は書かない
            ((Window)top).KeyPressQwerty(PhysicalKey.Enter, RawInputModifiers.None);
            Assert.Contains("\"Title\"", asset.Markup);
            Assert.True(box.IsFocused); // 確定しても欄に残る

            top.FocusManager!.ClearFocus(); // 続けてフォーカスが外れても二重に書かない
            vm.UndoEditCommand.Execute(null);
            Assert.DoesNotContain("Title", asset.Markup);
            Assert.Same(text, vm.SelectedNode);

            // Esc: 入力を捨てて今の値へ戻す(書き込まない)。
            box = Assert.IsType<TextBox>(vm.Details.Rows.First(r => r.Handle?.Path == "_text").Editor);
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();
            Assert.Same(window, TopLevel.GetTopLevel(box));
            string before = asset.Markup;
            box.Focus();
            box.SelectAll();
            ((Window)top).KeyTextInput("Discard");
            ((Window)top).KeyPressQwerty(PhysicalKey.Escape, RawInputModifiers.None);
            top.FocusManager!.ClearFocus();
            Assert.Equal(before, asset.Markup);
            Assert.Equal("Text", box.Text);
        }

        [AvaloniaFact]
        public void DeleteAndDuplicate_AreDisabledForTheRoot()
        {
            (UiLayoutEditorViewModel vm, _, _) = Mount();
            Assert.False(vm.DeleteSelectedCommand.CanExecute(null));
            Assert.False(vm.DuplicateSelectedCommand.CanExecute(null));

            UiWidgetNode button = vm.AddFromPalette("UiButton")!;
            Assert.True(vm.DuplicateSelectedCommand.CanExecute(null));
            vm.DuplicateSelectedCommand.Execute(null);
            Assert.Equal(2, vm.Roots[0].Children.Count);

            vm.SelectedNode = button;
            vm.DeleteSelectedCommand.Execute(null);
            Assert.Single(vm.Roots[0].Children);
            Assert.Same(vm.Roots[0], vm.SelectedNode);
        }
    }
}
