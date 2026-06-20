using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    public sealed class AssetTypeRegistry : IAssetTypeRegistry
    {
        private readonly Dictionary<AssetTypeId, AssetTypeDescriptor> _types = new();
        private readonly List<IAssetImporter> _importers = new();

        // ---- 型メタ ----

        public void RegisterType(AssetTypeDescriptor descriptor) => _types[descriptor.Type] = descriptor;

        public bool TryGetType(AssetTypeId type, out AssetTypeDescriptor descriptor) =>
            _types.TryGetValue(type, out descriptor!);

        public IReadOnlyCollection<AssetTypeDescriptor> Types => _types.Values;

        public IEnumerable<IAssetCreator> Creators =>
            _types.Values.Where(t => t.Creator != null).Select(t => t.Creator!);

        // ---- インポータ ----

        public void RegisterImporter(IAssetImporter importer) => _importers.Add(importer);

        public IReadOnlyList<IAssetImporter> Importers => _importers;

        public bool TryResolveImporter(string filePath, out IAssetImporter importer)
        {
            string ext = Path.GetExtension(filePath);
            // 後勝ち: 後から登録した(より特化した)インポータが既定を上書きする。
            for (int i = _importers.Count - 1; i >= 0; --i)
            {
                if (_importers[i].CanImport(ext))
                {
                    importer = _importers[i];
                    return true;
                }
            }
            importer = null!;
            return false;
        }
    }
}
