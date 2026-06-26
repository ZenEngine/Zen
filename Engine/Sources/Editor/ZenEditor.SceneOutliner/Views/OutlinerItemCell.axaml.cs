using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI;
using ZenEditor.Controls;

namespace ZenEditor.SceneOutliner.Views
{
    /// <summary>
    /// アウトライナー「Name」セル。表示/編集の切替とバインドは XAML 側。ここではインライン編集の
    /// 確定/取消イベントを Model(<see cref="AbstractSceneOutlinerTreeItem"/>)へ橋渡しするだけ
    /// (= バインドではなくイベント配線)。
    /// </summary>
    public partial class OutlinerItemCell : UserControl
    {
        public OutlinerItemCell()
        {
            InitializeComponent();
            if (this.FindControl<InlineEditTextBox>("Editor") is { } editor)
            {
                editor.Committed += (_, _) => (DataContext as AbstractSceneOutlinerTreeItem)?.CommitRename();
                editor.Cancelled += (_, _) => (DataContext as AbstractSceneOutlinerTreeItem)?.CancelRename();
            }
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);
    }
}
