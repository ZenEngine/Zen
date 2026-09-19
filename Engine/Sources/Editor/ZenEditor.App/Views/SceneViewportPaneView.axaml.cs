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

        /// <summary>
        /// 「表示 ▾」を開く直前に、チェック式 SearchPalette を組んで差し込む(メインビューポートと同型)。
        /// 項目は VM(<see cref="SceneViewportPaneViewModel.BuildShowFlagItems"/>)が組む = ここは配線のみ。
        /// </summary>
        private void OnShowFlyoutOpening(object? sender, System.EventArgs e)
        {
            if (DataContext is not SceneViewportPaneViewModel vm || sender is not Flyout flyout)
            {
                return;
            }
            var palette = new SearchPalette(vm.BuildShowFlagItems(), new SearchPaletteOptions
            {
                SearchThreshold = MenuSearch.DefaultThreshold,
            });
            palette.CloseRequested += flyout.Hide;
            flyout.Content = palette;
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
