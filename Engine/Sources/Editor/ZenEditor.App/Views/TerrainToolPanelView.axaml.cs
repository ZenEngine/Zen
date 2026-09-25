using Avalonia.Controls;
using Avalonia.Markup.Xaml;

namespace ZenEditor.App.Views
{
    public partial class TerrainToolPanelView : UserControl
    {
        public TerrainToolPanelView()
        {
            InitializeComponent();
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
