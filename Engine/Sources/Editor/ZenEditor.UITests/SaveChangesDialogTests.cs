using System.Threading.Tasks;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.UI;
using System.Linq;
using Avalonia.Controls;
using Avalonia.LogicalTree;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 未保存確認の 3 択。ここでの誤爆は編集内容の消失なので、**答えが取れなかったときは必ず Cancel** に倒す。
    /// </summary>
    public class SaveChangesDialogTests
    {
        [AvaloniaFact]
        public async Task WithoutAnOwner_TheAnswerIsCancel()
        {
            // ヘッドレス/オーナー無しではダイアログを出せない。既定を「保存しない」に倒すと、
            // その経路で終了したときに変更が黙って消える。
            SaveChangesResult result = await SaveChangesDialog.ShowAsync(
                null, "未保存の変更があります", "保存しますか?", new[] { new SaveChangesEntry("A") });
            Assert.Equal(SaveChangesChoice.Cancel, result.Choice);
        }

        [AvaloniaFact]
        public void UnsetResult_DefaultsToCancel()
        {
            // ShowDialog<T> は結果が設定されないまま閉じられる(X ボタン等)と default(T) を返す。
            // enum の 0 が Cancel であることが、その場合の安全弁。
            Assert.Equal(SaveChangesChoice.Cancel, default(SaveChangesChoice));
            Assert.Equal(SaveChangesChoice.Cancel, default(SaveChangesResult).Choice);
            Assert.Empty(default(SaveChangesResult).SelectedOrEmpty);
        }

        [AvaloniaFact]
        public void AllRowsStartChecked_AndUncheckingNarrowsTheSelection()
        {
            var dialog = new SaveChangesDialog("t", "m",
                new[] { new SaveChangesEntry("A", "/Game/A"), new SaveChangesEntry("B"), new SaveChangesEntry("C") });
            Assert.Equal(new[] { 0, 1, 2 }, dialog.CheckedIndices); // 既定は全部チェック

            CheckBox[] rows = RowsOf(dialog);
            rows[1].IsChecked = false;
            Assert.Equal(new[] { 0, 2 }, dialog.CheckedIndices);

            // 「すべて選択」: 一部のときに押すと全部チェック、全部のときに押すと全部外す。
            CheckBox all = AllOf(dialog);
            Assert.Null(all.IsChecked); // 一部 = 不定の表示
            all.IsChecked = false;      // 不定から押した(Avalonia の既定の遷移は外す側)
            Assert.Equal(new[] { 0, 1, 2 }, dialog.CheckedIndices);
            all.IsChecked = false;
            Assert.Empty(dialog.CheckedIndices);
        }

        // 行のチェックボックス = 一覧(ScrollViewer 内の StackPanel)の子。「すべて選択」は本文直下の CheckBox。
        private static CheckBox[] RowsOf(SaveChangesDialog dialog) =>
            dialog.GetLogicalDescendants().OfType<ScrollViewer>().Single()
                .GetLogicalDescendants().OfType<CheckBox>().ToArray();

        private static CheckBox AllOf(SaveChangesDialog dialog) =>
            dialog.GetLogicalDescendants().OfType<CheckBox>().Except(RowsOf(dialog)).Single();
    }
}
