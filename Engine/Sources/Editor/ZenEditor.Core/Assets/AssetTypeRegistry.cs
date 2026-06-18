
namespace ZenEditor.Core.Assets
{
    public sealed class AssetTypeRegistry : IAssetTypeRegistry
    {
        private readonly List<IAssetImporter> _registeredImporters = [];

        public void RegisterImporter(IAssetImporter importer)
        {
            _registeredImporters.Add(importer);
        }

        public IEnumerable<IAssetImporter> FindImporter(string filePath)
        {
            foreach (IAssetImporter assetImporter in _registeredImporters)
            {
                if (assetImporter.IsSupportingFile(filePath))
                {
                    yield return assetImporter;
                }
            }
        }
    }
}
