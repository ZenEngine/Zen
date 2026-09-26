using System.Linq;
using Avalonia.Controls;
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

            Assert.Equal(new[] { "表示", "編集" }, headers.Select(h => h.Title));
            Assert.False(headers[0].IsVisible); // 値の行に「すべて展開」は無い = 見出しも出さない
            Assert.True(headers[1].IsVisible);
        }
    }
}
