using System;
using System.Collections.Concurrent;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using ZenEditor.Core.Assets;
using ZenEditor.Image;

namespace ZenEditor.ContentsBrowser.Services
{
    /// <summary>
    /// .znasset の Thumbnail セクションを読み、Avalonia の <see cref="Bitmap"/> にして返す。
    /// 実パス単位でキャッシュし、デコード/読み込みはバックグラウンドで行う。
    /// </summary>
    public sealed class ThumbnailCache
    {
        private readonly ConcurrentDictionary<string, Task<Bitmap?>> _cache = new(StringComparer.OrdinalIgnoreCase);

        public Task<Bitmap?> GetAsync(string realPath) =>
            _cache.GetOrAdd(realPath, p => Task.Run(() => Load(p)));

        /// <summary>再インポート等で内容が変わったエントリを捨てる(次回再デコード)。</summary>
        public void Invalidate(string realPath) => _cache.TryRemove(realPath, out _);

        private static Bitmap? Load(string realPath)
        {
            try
            {
                if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header) || header.ThumbnailLength <= 0)
                {
                    return null;
                }
                byte[] blob = AssetFile.ReadThumbnail(realPath, header);
                if (!Thumbnail.TryUnpack(blob, out int width, out int height, out ReadOnlySpan<byte> rgba))
                {
                    return null;
                }
                return CreateBitmap(width, height, rgba);
            }
            catch
            {
                return null; // 壊れた/未対応サムネはグリフにフォールバック
            }
        }

        // RGBA8 → BGRA8 の WriteableBitmap(UI スレッド外で生成可。Image.Source 代入のみ UI スレッド)。
        private static WriteableBitmap CreateBitmap(int width, int height, ReadOnlySpan<byte> rgba)
        {
            byte[] bgra = new byte[width * height * 4];
            for (int i = 0; i < width * height; i++)
            {
                int s = i * 4;
                bgra[s] = rgba[s + 2];
                bgra[s + 1] = rgba[s + 1];
                bgra[s + 2] = rgba[s];
                bgra[s + 3] = rgba[s + 3];
            }

            var bitmap = new WriteableBitmap(
                new PixelSize(width, height), new Vector(96, 96), PixelFormat.Bgra8888, AlphaFormat.Unpremul);
            using (ILockedFramebuffer fb = bitmap.Lock())
            {
                int rowLen = width * 4;
                for (int y = 0; y < height; y++)
                {
                    Marshal.Copy(bgra, y * rowLen, IntPtr.Add(fb.Address, y * fb.RowBytes), rowLen);
                }
            }
            return bitmap;
        }
    }
}
