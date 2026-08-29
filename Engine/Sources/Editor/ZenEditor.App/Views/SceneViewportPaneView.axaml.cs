using Avalonia;
using Avalonia.Controls;
using ZenEditor.App.ViewModels;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// シーンビューポート追加ペイン(ツールバー+埋め込みホスト)。ホスト(ネイティブ窓の埋め込み)は
    /// View が生成・所有するため、アタッチ時に VM 経由でサービスへ登録する(MeshPreviewView と同型)。
    /// </summary>
    public partial class SceneViewportPaneView : UserControl
    {
        public SceneViewportPaneView()
        {
            InitializeComponent();
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (DataContext is SceneViewportPaneViewModel vm
                && this.FindControl<ExternalHwndHost>("Host") is { } host)
            {
                vm.AttachHost(host);
            }
        }
    }
}
