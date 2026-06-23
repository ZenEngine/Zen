namespace ZenEditor.Core.Assets
{
    public sealed class AssetImporterRegistry : IAssetImporterRegistry
    {
        private readonly List<IAssetImporter> _importers = new();

        public void RegisterImporter(IAssetImporter importer)
        {
            int i = 0;
            while (i < _importers.Count && _importers[i].Priority > importer.Priority)
            {
                ++i;
            }
            _importers.Insert(i, importer);
        }

        public IReadOnlyList<IAssetImporter> Importers => _importers;

        public IAssetImporter? FindImporter(string filePath)
        {
            string ext = Path.GetExtension(filePath);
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
