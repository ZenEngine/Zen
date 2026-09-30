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

        // 今の DataContext(行が再利用されて別の行へ付け替わったとき、前の行の編集を閉じるため)。
        private AbstractSceneOutlinerTreeItem? _item;

        protected override void OnDataContextChanged(System.EventArgs e)
        {
            base.OnDataContextChanged(e);
            // 編集中に行が回収 / 別の行へ付け替わると、編集欄の確定イベントは新しい行へ届き、前の行は
            // IsEditing=true のまま残る(以後その行の F2 で IsEditing が変わらず編集欄が出ない)。取り消して閉じる。
            if (_item is { IsEditing: true } previous && !ReferenceEquals(previous, DataContext))
            {
                previous.CancelRename();
            }
            _item = DataContext as AbstractSceneOutlinerTreeItem;
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);
    }
}
