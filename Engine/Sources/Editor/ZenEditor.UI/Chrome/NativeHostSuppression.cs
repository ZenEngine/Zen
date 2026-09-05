using System;
using System.Collections.Generic;

namespace ZenEditor.UI
{
    /// <summary>
    /// ネイティブ子ウィンドウ(埋め込みビューポート)を一時的に隠すグローバルスイッチ。
    /// Dock のドラッグ中に使う: ネイティブ HWND の上ではポインタが Avalonia に届かず、
    /// ドロップ先のアドナーも出ない(airspace)。ドラッグの間だけコンテナ HWND を隠すと、その下の
    /// Avalonia パネルが当たり判定を受け、ビューポートの左右上下へもドッキングできる。
    /// 複数の発生源(タブドラッグ / 浮き窓の移動)が重なっても「どれか 1 つでも有効なら抑制」。
    /// </summary>
    public static class NativeHostSuppression
    {
        private static readonly HashSet<string> Sources = new(StringComparer.Ordinal);

        /// <summary>抑制中か。</summary>
        public static bool IsActive => Sources.Count > 0;

        /// <summary>抑制状態の変化(引数=新しい IsActive)。UI スレッドで発火。</summary>
        public static event Action<bool>? Changed;

        /// <summary>発生源ごとに抑制を ON/OFF する。全発生源の OR が実効値。</summary>
        public static void Set(string source, bool active)
        {
            bool before = IsActive;
            if (active) { Sources.Add(source); } else { Sources.Remove(source); }
            bool after = IsActive;
            if (before != after)
            {
                Changed?.Invoke(after);
            }
        }
    }
}
