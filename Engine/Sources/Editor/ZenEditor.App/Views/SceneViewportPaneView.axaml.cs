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
        /// 表示フラグのドロップダウン: 右クリックメニューと同じ共通メニューで開く(カテゴリ = 見出し・チェックは
        /// 押しても閉じない・項目が多ければ検索欄)。項目は VM(<see cref="SceneViewportPaneViewModel.BuildShowFlagItems"/>)が組む = ここは配線のみ。
        /// 開くたびに組み直す = チェック表示は常に最新。
        /// </summary>
        private void OnShowFlagsClick(object? sender, Avalonia.Interactivity.RoutedEventArgs e)
        {
            if (DataContext is not SceneViewportPaneViewModel vm || sender is not Control button)
            {
                return;
            }
            var menu = new ContextMenu
            {
                ItemsSource = AvaloniaMenuFactory.BuildItemsWithSearch(CheckMenuNodes.FromItems(vm.BuildShowFlagItems())),
                Placement = PlacementMode.BottomEdgeAlignedLeft,
                PlacementTarget = button,
            };
            menu.Open(button);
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
