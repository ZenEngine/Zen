using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Avalonia.Media.Imaging;
using ZenEditor.Core.Assets;

namespace ZenEditor.UI.Services
{
    /// <summary>
    /// <see cref="IThumbnailService"/> の実装。<see cref="AssetId"/> → 仮想パス(<see cref="IAssetRegistry"/>)
    /// → 実パス(<see cref="IContentMount"/>)を解決し、.znasset の Thumbnail(JPEG)を読んで <see cref="Bitmap"/> へデコードする。
    ///
    /// 直近アクセス順(LRU)で<b>件数を上限</b>し、巨大フォルダを延々スクロールしても warm 集合だけ保持する。
    /// 上限超過分はキャッシュから外す(=強参照を手放す)だけで <b>Dispose はしない</b>: 可視中の
    /// <c>Image.Source</c> が同じ Bitmap を強参照していることがあり、破棄すると use-after-dispose になるため。
    /// 消費側(AssetViewItem / ノード VM)は Bitmap を弱参照 or 差し替えで持つので、warm 集合からも表示からも
    /// 外れたものは GC が回収する(UE の FAssetThumbnailPool 流)。
    /// </summary>
    public sealed class ThumbnailService : IThumbnailService
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly int _capacity;
        private readonly object _gate = new();
        private readonly Dictionary<AssetId, LinkedListNode<Entry>> _map = new();
        private readonly LinkedList<Entry> _lru = new(); // First = 最も最近使った, Last = 最も古い

        /// <param name="capacity">保持する Bitmap の最大件数(既定 1024)。サムネは長辺 256px(~256KB)。</param>
        public ThumbnailService(IAssetRegistry registry, IContentMount mount, int capacity = 1024)
        {
            _registry = registry;
            _mount = mount;
            _capacity = Math.Max(1, capacity);
        }

        public Task<Bitmap?> GetAsync(AssetId id)
        {
            if (!id.IsValid)
            {
                return Task.FromResult<Bitmap?>(null);
            }
            lock (_gate)
            {
                if (_map.TryGetValue(id, out LinkedListNode<Entry>? node))
                {
                    _lru.Remove(node);
                    _lru.AddFirst(node); // 触れたので most-recently used へ
                    return node.Value.Task;
                }

                Task<Bitmap?> task = Task.Run(() => Load(id));
                var added = new LinkedListNode<Entry>(new Entry(id, task));
                _map[id] = added;
                _lru.AddFirst(added);
                Trim();
                return task;
            }
        }

        public event Action<AssetId>? Invalidated;

        public void Invalidate(AssetId id)
        {
            lock (_gate)
            {
                if (_map.Remove(id, out LinkedListNode<Entry>? node))
                {
                    _lru.Remove(node);
                }
            }
            Invalidated?.Invoke(id); // 表示側(タイル)の再取得トリガ(lock 外=再入安全)
        }

        // 上限超過分を LRU 末尾(最も古い)から外す。Dispose しない理由はクラスのコメント参照。
        private void Trim()
        {
            while (_map.Count > _capacity && _lru.Last is { } last)
            {
                _lru.RemoveLast();
                _map.Remove(last.Value.Id);
            }
        }

        // id → 実パス → .znasset Thumbnail(JPEG)→ Bitmap。壊れた/未対応/未生成はグリフにフォールバック(null)。
        private Bitmap? Load(AssetId id)
        {
            try
            {
                if (!_registry.TryGetAsset(id, out AssetRecord record)
                    || !_mount.TryResolve(record.Path, out string realPath)
                    || string.IsNullOrEmpty(realPath))
                {
                    return null;
                }
                if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header) || header.ThumbnailLength <= 0)
                {
                    return null;
                }
                byte[] blob = AssetFile.ReadThumbnail(realPath, header);
                // サムネは JPEG バイト列。Skia(Avalonia)がデコードする。UI スレッド外で生成可
                // (Image.Source への代入のみ UI スレッド)。
                using var stream = new MemoryStream(blob, writable: false);
                return new Bitmap(stream);
            }
            catch
            {
                return null;
            }
        }

        private readonly record struct Entry(AssetId Id, Task<Bitmap?> Task);
    }
}
