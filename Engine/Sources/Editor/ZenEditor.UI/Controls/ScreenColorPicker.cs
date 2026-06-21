using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// 画面上の 1 ピクセルをスポイトで拾う(Windows のみ)。透明な全画面オーバーレイでクリックを捕まえ、
    /// カーソル位置の sRGB 色を GDI で取得する。Esc でキャンセル。
    /// </summary>
    public static class ScreenColorPicker
    {
        public static bool IsSupported => OperatingSystem.IsWindows();

        /// <summary>sRGB(0-255)を返す。キャンセル時は null。</summary>
        public static async Task<(byte R, byte G, byte B)?> PickAsync()
        {
            if (!IsSupported)
            {
                return null;
            }

            var tcs = new TaskCompletionSource<(byte, byte, byte)?>();
            var overlay = new Window
            {
                SystemDecorations = SystemDecorations.None,
                ShowInTaskbar = false,
                CanResize = false,
                Topmost = true,
                WindowState = WindowState.FullScreen,
                // ほぼ透明(alpha=1)。完全透明だとクリックを拾わない環境があるため極小の不透明度。
                Background = new SolidColorBrush(Color.FromArgb(1, 0, 0, 0)),
                Cursor = new Cursor(StandardCursorType.Cross),
            };

            void Finish((byte, byte, byte)? result)
            {
                tcs.TrySetResult(result);
                overlay.Close();
            }

            overlay.PointerPressed += (_, _) =>
                Finish(GetCursorPos(out POINT pt) ? SamplePixel(pt.X, pt.Y) : null);
            overlay.KeyDown += (_, e) =>
            {
                if (e.Key == Key.Escape) { Finish(null); }
            };

            overlay.Show();
            overlay.Activate();
            return await tcs.Task;
        }

        private static (byte, byte, byte) SamplePixel(int x, int y)
        {
            IntPtr dc = GetDC(IntPtr.Zero);
            uint col = GetPixel(dc, x, y);
            ReleaseDC(IntPtr.Zero, dc);
            // COLORREF は 0x00BBGGRR。
            return ((byte)(col & 0xFF), (byte)((col >> 8) & 0xFF), (byte)((col >> 16) & 0xFF));
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct POINT { public int X; public int Y; }

        [DllImport("user32.dll")] private static extern bool GetCursorPos(out POINT p);
        [DllImport("user32.dll")] private static extern IntPtr GetDC(IntPtr hWnd);
        [DllImport("user32.dll")] private static extern int ReleaseDC(IntPtr hWnd, IntPtr hDC);
        [DllImport("gdi32.dll")] private static extern uint GetPixel(IntPtr hdc, int x, int y);
    }
}
