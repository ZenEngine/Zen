using System;
using System.Threading.Tasks;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 画面上の 1 ピクセルの色をスポイトで拾う seam。Avalonia にはクロスプラットフォームの
    /// 画面ピクセル取得 API が無いため、プラットフォームホスト(Windows なら GDI)が実装して
    /// <see cref="ColorView.ScreenColorProvider"/> に注入する。null(未提供)ならスポイトボタンは出ない。
    /// </summary>
    public interface IScreenColorProvider
    {
        /// <summary>
        /// sRGB(0-255)を返す。ユーザーがキャンセル(Esc)した場合は null。
        /// <paramref name="onPreview"/> はピック中にカーソル下の色が変わるたびに UI スレッドで呼ばれる
        /// (リアルタイムプレビュー用。確定/キャンセルの後は呼ばれない)。
        /// </summary>
        Task<(byte R, byte G, byte B)?> PickAsync(Action<(byte R, byte G, byte B)>? onPreview = null);
    }
}
