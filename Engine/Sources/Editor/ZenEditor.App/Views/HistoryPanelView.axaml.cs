using Avalonia.Controls;
using Avalonia.Markup.Xaml;

namespace ZenEditor.App.Views
{
    public partial class HistoryPanelView : UserControl
    {
        public HistoryPanelView()
        {
            InitializeComponent();
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
