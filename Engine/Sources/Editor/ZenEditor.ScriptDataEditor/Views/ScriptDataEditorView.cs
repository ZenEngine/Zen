using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.ScriptDataEditor.ViewModels;

namespace ZenEditor.ScriptDataEditor.Views
{
    /// <summary>
    /// ScriptData 資産エディタのビュー(コードで組む)。上 = クラス名・保存、中 = 問題の表示、下 = 値の詳細パネル。
    /// ロジックは <see cref="ScriptDataEditorViewModel"/>。
    /// </summary>
    public sealed class ScriptDataEditorView : UserControl
    {
        public ScriptDataEditorView()
        {
            var typeText = new TextBlock { VerticalAlignment = VerticalAlignment.Center, FontWeight = FontWeight.SemiBold };
            typeText.Bind(TextBlock.TextProperty, new Binding(nameof(ScriptDataEditorViewModel.TypeText)));
            var save = new Button { Content = "Save", Margin = new Thickness(8, 0, 0, 0) };
            save.Bind(Button.CommandProperty, new Binding(nameof(ScriptDataEditorViewModel.SaveCommand)));
            var toolbar = new DockPanel { Margin = new Thickness(8, 6), LastChildFill = false };
            DockPanel.SetDock(typeText, Dock.Left);
            DockPanel.SetDock(save, Dock.Right);
            toolbar.Children.Add(typeText);
            toolbar.Children.Add(save);

            var problem = new TextBlock
            {
                Margin = new Thickness(8, 0, 8, 6),
                TextWrapping = TextWrapping.Wrap,
                Foreground = new SolidColorBrush(Color.Parse("#FFE0A040")),
            };
            problem.Bind(TextBlock.TextProperty, new Binding(nameof(ScriptDataEditorViewModel.Problem)));
            problem.Bind(IsVisibleProperty, new Binding(nameof(ScriptDataEditorViewModel.Problem))
            {
                Converter = Avalonia.Data.Converters.StringConverters.IsNotNullOrEmpty,
            });

            var details = new ZenEditor.DetailPanel.Views.DetailPanel();
            details.Bind(DataContextProperty, new Binding(nameof(ScriptDataEditorViewModel.Details)));

            var root = new DockPanel();
            DockPanel.SetDock(toolbar, Dock.Top);
            DockPanel.SetDock(problem, Dock.Top);
            root.Children.Add(toolbar);
            root.Children.Add(problem);
            root.Children.Add(details);
            Content = root;
        }
    }
}
