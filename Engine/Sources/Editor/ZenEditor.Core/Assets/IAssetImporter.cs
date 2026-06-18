
namespace ZenEditor.Core.Assets
{
    public interface IAssetImporter
    {
        string SupportedFileExtensions { get; }

        bool IsSupportingFile(string filePath);
    }
}
