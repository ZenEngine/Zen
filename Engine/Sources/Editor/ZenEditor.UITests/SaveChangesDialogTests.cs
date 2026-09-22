using System.Threading.Tasks;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.UI;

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
            Assert.Equal(SaveChangesChoice.Cancel,
                await SaveChangesDialog.ShowAsync(null, "未保存の変更があります", "保存しますか?", "・A"));
        }

        [AvaloniaFact]
        public void UnsetResult_DefaultsToCancel()
        {
            // ShowDialog<T> は結果が設定されないまま閉じられる(X ボタン等)と default(T) を返す。
            // enum の 0 が Cancel であることが、その場合の安全弁。
            Assert.Equal(SaveChangesChoice.Cancel, default(SaveChangesChoice));
        }
    }
}
