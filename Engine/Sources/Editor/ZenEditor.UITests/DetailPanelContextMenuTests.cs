using System.Linq;
using Avalonia;
using Avalonia.Controls;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection;
using ZenEditor.Core.Assets;
using Avalonia.Controls.Primitives;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>詳細パネルの行の右クリックメニューも、右クリックメニュー共通の見出し付き(値の行 = 「編集」、開閉する行 = 「表示」)。</summary>
    public class DetailPanelContextMenuTests
    {
        private sealed class Settings
        {
            public string Note { get; set; } = "plain";
        }

        [AvaloniaFact]
        public void ValueRowMenu_ShowsTheEditHeader_AndHidesTheExpandSection()
        {
            var settings = new Settings();
            ConfigSchema schema = ConfigReflector.BuildSchema(settings.GetType());
            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            vm.SetObject(schema.Root, new NativeTarget(settings));
            var panel = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };
            var window = new Window { Content = panel, Width = 500, Height = 400 };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();

            DetailRow note = vm.Rows.First(r => r.Header == "Note");
            Panel rowPanel = panel.GetVisualDescendants().OfType<Panel>()
                .First(p => p.ContextMenu != null && ReferenceEquals(p.DataContext, note));
            ContextMenu menu = rowPanel.ContextMenu!;
            menu.Open(rowPanel); // 行(DataContext)は開いたときに届く
            Dispatcher.UIThread.RunJobs();
            MenuSectionHeader[] headers = menu.Items.OfType<MenuSectionHeader>().ToArray();

            Assert.Equal(new[] { "表示", "コンポーネント", "編集" }, headers.Select(h => h.Title));
            Assert.False(headers[0].IsVisible); // 値の行に「すべて展開」は無い = 見出しも出さない
            Assert.False(headers[1].IsVisible); // コンポーネントの操作(削除)は見出しの行だけ
            Assert.True(headers[2].IsVisible);
        }

        // ===== コンポーネント見出しの ⋮ とスクロールバー =====

        private static (Window Window, ZenEditor.DetailPanel.Views.DetailPanel View, DetailPanelViewModel Vm, Entity Entity) BuildEntityPanel(double height)
        {
            TypeRegistry reg = ZenEditor.Reflection.Mock.MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("PointLightComponent")!;
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(reg);
            var entity = new Entity("E");
            for (int i = 0; i < 12; i++)
            {
                entity.AddComponent(new ComponentInstance(cls, DefaultValues.ForClass(reg, cls)));
            }
            level.Entities.Add(entity);
            var history = new ZenEditor.UndoRedo.UndoRedoHistory();
            var document = new EntityDocument(level, history);
            var vm = new DetailPanelViewModel(history, reg, new SelectionService(), editors: new PropertyEditorRegistry(), document: document);
            vm.SetEntity(entity);
            var view = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };
            var window = new Window { Width = 420, Height = height, Content = view };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout();
            return (window, view, vm, entity);
        }

        private static Button KebabOf(ZenEditor.DetailPanel.Views.DetailPanel view) =>
            view.GetVisualDescendants().OfType<Button>().First(b => b.Content as string == "⋮" && b.IsEffectivelyVisible);

        /// <summary>
        /// コンポーネントの削除は見出しの ⋮(= この行の右クリックと同じメニュー)の中。常設の ✕ は置かない(誤って押しにくく)。
        /// ⋮ で開いた後も、右クリックはポインタ位置に出る(⋮ の配置を残さない)。
        /// </summary>
        [AvaloniaFact]
        public void ComponentHeaderKebab_OpensTheRowMenu_WithRemove_AndRightClickPlacementIsRestored()
        {
            (Window _, ZenEditor.DetailPanel.Views.DetailPanel view, DetailPanelViewModel _, Entity entity) = BuildEntityPanel(700);
            Assert.DoesNotContain(view.GetVisualDescendants().OfType<Button>(), b => b.Content as string == "✕"); // ✕ は無い

            Button kebab = KebabOf(view);
            Control host = kebab;
            while (host.ContextMenu == null)
            {
                host = (Control)host.GetVisualParent()!;
            }
            ContextMenu menu = host.ContextMenu!;
            PlacementMode rightClickPlacement = menu.Placement;

            kebab.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
            Dispatcher.UIThread.RunJobs();
            Assert.True(menu.IsOpen);
            MenuItem remove = menu.Items.OfType<MenuItem>().Single(m => m.Header as string == "削除");
            Assert.True(remove.IsVisible);
            Assert.Contains(menu.Items.OfType<MenuSectionHeader>(), h => h.Title == "コンポーネント" && h.IsVisible);

            int before = entity.Components.Count;
            remove.Command!.Execute(remove.CommandParameter);
            menu.Close();
            Dispatcher.UIThread.RunJobs();
            Assert.Equal(before - 1, entity.Components.Count);
            Assert.Equal(rightClickPlacement, menu.Placement); // 右クリックの配置へ戻る
        }

        /// <summary>スクロールバーは内容に重ならない = 見出し右端の ⋮ がバーの左にある(Unity / UE の詳細パネルと同じ)。</summary>
        [AvaloniaFact]
        public void ScrollBar_DoesNotOverlapTheRowContent()
        {
            (Window window, ZenEditor.DetailPanel.Views.DetailPanel view, DetailPanelViewModel _, Entity _) = BuildEntityPanel(160);
            Dispatcher.UIThread.RunJobs();
            window.UpdateLayout(); // 内容の高さが決まってからバーの表示が決まる(もう 1 周)
            ScrollViewer viewer = view.FindControl<ListBox>("RowList")!.GetVisualDescendants().OfType<ScrollViewer>().First();
            Assert.False(viewer.AllowAutoHide);
            // 一覧自身のバー(行の中の入力欄が持つ入れ子の ScrollViewer のバーではなく)。
            ScrollBar bar = viewer.GetVisualDescendants().OfType<ScrollBar>()
                .First(b => b.Orientation == Avalonia.Layout.Orientation.Vertical && ReferenceEquals(b.TemplatedParent, viewer));
            Assert.True(bar.IsEffectivelyVisible && bar.Bounds.Width > 0, "縦のスクロールバーが出ていない(内容が短い)");

            Button kebab = KebabOf(view);
            double kebabRight = kebab.TranslatePoint(new Avalonia.Point(kebab.Bounds.Width, 0), window)!.Value.X;
            double barLeft = bar.TranslatePoint(new Avalonia.Point(0, 0), window)!.Value.X;
            Assert.True(kebabRight <= barLeft + 0.5, $"⋮ の右端 {kebabRight} がスクロールバー {barLeft} に重なる");
        }
    }
}
