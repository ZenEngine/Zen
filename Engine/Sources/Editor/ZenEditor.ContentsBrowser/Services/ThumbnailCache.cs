using System;
using System.Collections.Generic;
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
    ///
    /// 直近アクセス順(LRU)で<b>件数を上限</b>し、巨大フォルダを延々スクロールしても warm 集合だけを保持する。
    /// 上限超過分はキャッシュから外す(=強参照を手放す)だけで <b>Dispose はしない</b>:可視中の
    /// <c>Image.Source</c> が同じ Bitmap を強参照していることがあり、破棄すると use-after-dispose になるため。
    /// <see cref="AssetViewItem"/> 側は Bitmap を弱参照で持つので、warm 集合からも表示からも外れたものは GC が回収する。
    /// (UE の FAssetThumbnailPool 流:可視 + 近傍だけを生かす。)
    /// </summary>
    public sealed class ThumbnailCache
    {
        private readonly int _capacity;
        private readonly object _gate = new();
        private readonly Dictionary<string, LinkedListNode<Entry>> _map;
        private readonly LinkedList<Entry> _lru = new(); // First = 最も最近使った, Last = 最も古い

        /// <param name="capacity">保持する Bitmap の最大件数(既定 1024)。サムネは最大 128px(=64KB)なので最悪 ~64MB。</param>
        public ThumbnailCache(int capacity = 1024)
        {
            _capacity = Math.Max(1, capacity);
            _map = new Dictionary<string, LinkedListNode<Entry>>(StringComparer.OrdinalIgnoreCase);
        }

        public Task<Bitmap?> GetAsync(string realPath)
        {
            lock (_gate)
            {
                if (_map.TryGetValue(realPath, out LinkedListNode<Entry>? node))
                {
                    _lru.Remove(node);
                    _lru.AddFirst(node); // 触れたので most-recently used へ
                    return node.Value.Task;
                }

                Task<Bitmap?> task = Task.Run(() => Load(realPath));
                var added = new LinkedListNode<Entry>(new Entry(realPath, task));
                _map[realPath] = added;
                _lru.AddFirst(added);
                Trim();
                return task;
            }
        }

        /// <summary>再インポート等で内容が変わったエントリを捨てる(次回再デコード)。</summary>
        public void Invalidate(string realPath)
        {
            lock (_gate)
            {
                if (_map.Remove(realPath, out LinkedListNode<Entry>? node))
                {
                    _lru.Remove(node);
                }
            }
        }

        // 上限超過分を LRU 末尾(最も古い)から外す。Dispose しない理由はクラスのコメント参照。
        private void Trim()
        {
            while (_map.Count > _capacity && _lru.Last is { } last)
            {
                _lru.RemoveLast();
                _map.Remove(last.Value.Path);
            }
        }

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

        private readonly record struct Entry(string Path, Task<Bitmap?> Task);
    }
}
