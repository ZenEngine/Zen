using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Media;
using ZenEditor.ScriptDataEditor.ViewModels;

namespace ZenEditor.ScriptDataEditor.Views
{
    /// <summary>レベル設定タブのビュー(コードで組む)。上 = 案内(レベルが無いとき)、下 = 詳細パネル。</summary>
    public sealed class LevelSettingsView : UserControl
    {
        public LevelSettingsView()
        {
            var notice = new TextBlock
            {
                Margin = new Thickness(8, 6),
                TextWrapping = TextWrapping.Wrap,
                Opacity = 0.7,
            };
            notice.Bind(TextBlock.TextProperty, new Binding(nameof(LevelSettingsViewModel.Notice)));
            notice.Bind(IsVisibleProperty, new Binding(nameof(LevelSettingsViewModel.Notice))
            {
                Converter = Avalonia.Data.Converters.StringConverters.IsNotNullOrEmpty,
            });

            var details = new ZenEditor.DetailPanel.Views.DetailPanel();
            details.Bind(DataContextProperty, new Binding(nameof(LevelSettingsViewModel.Details)));

            var root = new DockPanel();
            DockPanel.SetDock(notice, Dock.Top);
            root.Children.Add(notice);
            root.Children.Add(details);
            Content = root;
        }
    }
}
