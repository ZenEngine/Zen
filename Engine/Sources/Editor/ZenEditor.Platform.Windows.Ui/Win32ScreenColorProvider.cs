using System;
using System.Runtime.Versioning;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;
using Windows.Win32;
using Windows.Win32.Foundation;
using Windows.Win32.Graphics.Gdi;
using ZenEditor.Controls;

namespace ZenEditor.Platform.Windows.Ui
{
    /// <summary>
    /// <see cref="IScreenColorProvider"/> の Windows 実装。透明な全画面オーバーレイでクリックを捕まえ、
    /// カーソル位置の sRGB 色を GDI(<c>GetPixel</c>)で取得する。Esc でキャンセル。
    /// 汎用ウィジェット(ZenEditor.Controls)はこの実装を知らず、ホストが DI で結線する。
    /// </summary>
    [SupportedOSPlatform("windows5.0")]
    public sealed class Win32ScreenColorProvider : IScreenColorProvider
    {
        public async Task<(byte R, byte G, byte B)?> PickAsync(Action<(byte R, byte G, byte B)>? onPreview = null)
        {
            var tcs = new TaskCompletionSource<(byte, byte, byte)?>();
            bool finished = false;
            (byte, byte, byte)? lastPreview = null;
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
                finished = true;
                tcs.TrySetResult(result);
                overlay.Close();
            }

            // ピック中はカーソル下の色を随時通知する(同じ色なら通知しない)。
            void Preview()
            {
                if (finished || onPreview == null || !PInvoke.GetCursorPos(out System.Drawing.Point pt))
                {
                    return;
                }
                (byte, byte, byte) sample = SamplePixel(pt.X, pt.Y);
                if (lastPreview != sample)
                {
                    lastPreview = sample;
                    onPreview(sample);
                }
            }

            overlay.PointerMoved += (_, _) => Preview();
            overlay.PointerPressed += (_, _) =>
                Finish(PInvoke.GetCursorPos(out System.Drawing.Point pt) ? SamplePixel(pt.X, pt.Y) : null);
            overlay.KeyDown += (_, e) =>
            {
                if (e.Key == Key.Escape) { Finish(null); }
            };

            overlay.Opened += (_, _) => Preview(); // 開いた直後の位置も反映
            overlay.Show();
            overlay.Activate();
            return await tcs.Task;
        }

        private static (byte, byte, byte) SamplePixel(int x, int y)
        {
            HDC dc = PInvoke.GetDC(HWND.Null);
            try
            {
                COLORREF col = PInvoke.GetPixel(dc, x, y);
                // COLORREF は 0x00BBGGRR。
                uint v = col.Value;
                return ((byte)(v & 0xFF), (byte)((v >> 8) & 0xFF), (byte)((v >> 16) & 0xFF));
            }
            finally
            {
                _ = PInvoke.ReleaseDC(HWND.Null, dc);
            }
        }
    }
}
