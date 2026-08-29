using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Presenters;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>EditorTitleBar.RightContent: メニューの右・キャプションボタンの左に出る(開いているプロジェクト名の置き場)。</summary>
    public sealed class EditorTitleBarTests
    {
        [AvaloniaFact]
        public void RightContent_RendersBetweenMenuAndCaptionButtons()
        {
            var bar = new EditorTitleBar();
            var label = new TextBlock { Text = "Sandbox" };
            bar.RightContent = label;
            var window = new Window { Content = bar, Width = 600, Height = 34 };
            window.Show();

            ContentPresenter host = bar.GetVisualDescendants().OfType<ContentPresenter>().First(p => p.Name == "RightHost");
            Assert.True(host.IsVisible);
            Assert.Same(label, host.Content);
            Assert.Contains(label, bar.GetVisualDescendants());

            Menu menu = bar.Menu;
            Button minimize = bar.GetVisualDescendants().OfType<Button>().First(b => b.Name == "MinimizeButton");
            double labelX = label.TranslatePoint(new Point(0, 0), bar)!.Value.X;
            double menuX = menu.TranslatePoint(new Point(0, 0), bar)!.Value.X;
            double minimizeX = minimize.TranslatePoint(new Point(0, 0), bar)!.Value.X;
            Assert.True(menuX < labelX, "RightContent はメニューの右");
            Assert.True(labelX + label.Bounds.Width <= minimizeX, "RightContent はキャプションボタンの左");

            bar.RightContent = null;
            Assert.False(host.IsVisible);
        }
    }
}
