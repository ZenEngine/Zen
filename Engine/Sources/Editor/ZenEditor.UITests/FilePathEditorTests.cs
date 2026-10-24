using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;

namespace ZenEditor.UITests
{
    /// <summary>[FilePath] の string は DetailPanel で「テキスト + …ボタン」になる(素の string は TextBox のまま)。</summary>
    public class FilePathEditorTests
    {
        private sealed class Settings
        {
            [FilePath(Extensions = "exe")]
            public string Exe { get; set; } = "C:/tools/app.exe";

            public string Note { get; set; } = "plain";
        }

        [AvaloniaFact]
        public void FilePathProperty_RendersTextBoxWithBrowseButton()
        {
            var settings = new Settings();
            ConfigSchema schema = ConfigReflector.BuildSchema(settings.GetType());
            var vm = new DetailPanelViewModel(undo: null, registry: schema.Registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            vm.SetObject(schema.Root, new NativeTarget(settings));

            DetailRow exeRow = vm.Rows.First(r => r.Header == "Exe");
            var dock = Assert.IsType<DockPanel>(exeRow.Editor);
            var browse = Assert.IsType<Button>(dock.Children[0]); // Dock.Right の「…」
            Assert.Equal("…", browse.Content);
            var text = Assert.IsType<TextBox>(dock.Children[1]);
            Assert.Equal("C:/tools/app.exe", text.Text);

            DetailRow noteRow = vm.Rows.First(r => r.Header == "Note");
            Assert.IsType<TextBox>(noteRow.Editor); // 属性なし = 従来どおり
        }
    }
}
