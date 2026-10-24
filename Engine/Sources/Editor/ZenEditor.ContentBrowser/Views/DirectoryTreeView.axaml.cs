using Avalonia.Controls;
using Avalonia.Markup.Xaml;

namespace ZenEditor.ContentBrowser.Views
{
    public partial class DirectoryTreeView : UserControl
    {
        public DirectoryTreeView()
        {
            InitializeComponent();
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
