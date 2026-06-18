


namespace ZenEditor.Core.Assets
{
    public abstract class AbstractAssetImporter : IAssetImporter
    {
        public abstract string SupportedFileExtensions { get; }

        public bool IsSupportingFile(string filePath)
        {
            string? extension = Path.GetExtension(filePath);
            if (string.IsNullOrEmpty(extension))
            {
                return false;
            }

            HashSet<string> extensionSet = new HashSet<string>(SupportedFileExtensions.Split(','));
            return extensionSet.Contains(extension);
        }
    }
}
