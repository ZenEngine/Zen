using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// Prefab 資産をディスクから同期的に引く(マージは読込/保存の途中で走るので await できない)。
    /// 実体は <see cref="AssetSerializer"/> + コンテンツマウント。一度読んだものは保持する
    /// (1 レベルに同じ Prefab が何十個も置かれるため)。
    /// </summary>
    public sealed class PrefabSource : IPrefabSource
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly Dictionary<AssetId, PrefabAsset?> _cache = new();

        public PrefabSource(IAssetRegistry registry, IContentMount mount, AssetSerializer serializer)
        {
            _registry = registry;
            _mount = mount;
            _serializer = serializer;
        }

        /// <summary>Prefab が保存されたら捨てる(次のマージで読み直す = 伝播の起点)。</summary>
        public void Invalidate(AssetId id) => _cache.Remove(id);

        /// <summary>
        /// 作りたてを直接載せる。**作成直後に配置する**経路(エンティティ → Prefab 化のドロップ)で要る ──
        /// コンテンツの索引(ContentDatabase)は非同期増分なので、書いた直後の id はまだ引けないことがある。
        /// </summary>
        public void Prime(AssetId id, PrefabAsset prefab) => _cache[id] = prefab;

        // 編集中(未保存)のテンプレート。ディスクのキャッシュとは別に持つ(閉じたら外してディスクへ戻すため)。
        private readonly Dictionary<AssetId, PrefabAsset> _live = new();

        public void SetLive(AssetId id, PrefabAsset? prefab)
        {
            if (prefab == null)
            {
                _live.Remove(id);
            }
            else
            {
                _live[id] = prefab;
            }
        }

        /// <summary>
        /// **保存済みの内容だけ**を返すビュー(cook 用)。cooked はソースの保存内容から作るものなので、
        /// 未保存の編集(保存せずに閉じれば消える)を焼かない。
        /// </summary>
        public IPrefabSource Saved => _saved ??= new SavedView(this);

        private SavedView? _saved;

        private sealed class SavedView : IPrefabSource
        {
            private readonly PrefabSource _owner;

            public SavedView(PrefabSource owner) => _owner = owner;

            public PrefabAsset? Load(AssetId id) => _owner.LoadSaved(id);

            public void Invalidate(AssetId id) => _owner.Invalidate(id);
        }

        public PrefabAsset? Load(AssetId id) =>
            _live.TryGetValue(id, out PrefabAsset? live) ? live : LoadSaved(id);

        private PrefabAsset? LoadSaved(AssetId id)
        {
            if (_cache.TryGetValue(id, out PrefabAsset? cached))
            {
                return cached;
            }
            PrefabAsset? asset = Read(id);
            _cache[id] = asset;
            return asset;
        }

        private PrefabAsset? Read(AssetId id)
        {
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string absolutePath))
            {
                return null;
            }
            return _serializer.Read(absolutePath) as PrefabAsset;
        }
    }
}
