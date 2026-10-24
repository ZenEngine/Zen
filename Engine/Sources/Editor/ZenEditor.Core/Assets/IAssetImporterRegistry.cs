namespace ZenEditor.Core.Assets
{
    public interface IAssetImporterRegistry
    {
        void RegisterImporter(IAssetImporter importer);

        IReadOnlyList<IAssetImporter> Importers { get; }

        IAssetImporter? FindImporter(string filePath);
    }
}
