using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using ZenEditor.App.ViewModels;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    public partial class MeshPreviewView : UserControl
    {
        public MeshPreviewView()
        {
            InitializeComponent();
            DataContextChanged += (_, _) =>
            {
                if (DataContext is MeshPreviewViewModel vm)
                {
                    vm.AttachHost(this.FindControl<ExternalHwndHost>("Host")!);
                }
            };
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
