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

        public PrefabAsset? Load(AssetId id)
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
