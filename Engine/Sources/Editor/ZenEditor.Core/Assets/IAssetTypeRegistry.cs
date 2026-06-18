
namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセットの型に紐づく情報を保持するインターフェース。
    /// </summary>
    public interface IAssetTypeRegistry
    {
        void RegisterImporter(IAssetImporter importer);

        IEnumerable<IAssetImporter> FindImporter(string filePath);
    }
}
