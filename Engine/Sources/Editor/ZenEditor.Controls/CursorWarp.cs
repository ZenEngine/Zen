using System;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using Avalonia;

namespace ZenEditor.Controls
{
    /// <summary>
    /// スクラブ中に画面端へ達したカーソルを反対側へ巻く(無制限ドラッグ)。Avalonia に相当 API が無いため Win32 直呼び。
    /// Controls で唯一の P/Invoke で、ここに隔離する(非 Windows では <see cref="IsSupported"/>=false・ドラッグは画面端で止まるだけ)。
    /// 毎ムーブの固定位置への警告はしない(カーソルは見えたまま普通に動く)。
    /// </summary>
    internal static class CursorWarp
    {
        public static bool IsSupported => OperatingSystem.IsWindows();

        public static void To(PixelPoint screen)
        {
            if (OperatingSystem.IsWindows())
            {
                _ = SetCursorPos(screen.X, screen.Y);
            }
        }

        [SupportedOSPlatform("windows")]
        [DllImport("user32.dll")]
        private static extern bool SetCursorPos(int x, int y);
    }
}
