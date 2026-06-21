

namespace ZenEditor.Core.Assets
{
    public sealed class AssetTypeRegistry : IAssetTypeRegistry
    {
        private readonly Dictionary<Type, AssetTypeDescriptor> _types = new();
        private readonly Dictionary<uint, Type> _byWireId = new(); // ヘッダ uint → CLR 型(シリアライズ境界の逆引き)
        private readonly List<IAssetImporter> _importers = new();

        // ---- 型メタ ----

        public void RegisterType(AssetTypeDescriptor descriptor)
        {
            _types[descriptor.Type] = descriptor;
            _byWireId[AssetTypeKey.Of(descriptor.Type)] = descriptor.Type;
        }

        public bool TryGetType(Type type, out AssetTypeDescriptor descriptor) =>
            _types.TryGetValue(type, out descriptor!);

        public bool TryGetTypeByWireId(uint wireId, out Type? type) =>
            _byWireId.TryGetValue(wireId, out type);

        public IReadOnlyCollection<AssetTypeDescriptor> Types => _types.Values;

        public IEnumerable<AssetTypeDescriptor> CreatableTypes =>
            _types.Values.Where(t => t.Factory != null);

        // ---- インポータ ----

        // _importers は常に Priority 降順・同値は新しい方が前、で保つ(解決を先頭マッチで短絡するため)。
        public void RegisterImporter(IAssetImporter importer)
        {
            int i = 0;
            while (i < _importers.Count && _importers[i].Priority > importer.Priority)
            {
                ++i; // より高 Priority は前へ。同値の手前で止める=新しい方が前(後勝ち)。
            }
            _importers.Insert(i, importer);
        }

        public IReadOnlyList<IAssetImporter> Importers => _importers;

        public IAssetImporter? FindImporter(string filePath)
        {
            string ext = Path.GetExtension(filePath);
            // ソート済みなので、最初に扱えるものが勝者(Priority 最大、同値は後勝ち)。
            foreach (IAssetImporter candidate in _importers)
            {
                if (candidate.CanImport(ext))
                {
                    return candidate;
                }
            }
            return null;
        }
    }
}
