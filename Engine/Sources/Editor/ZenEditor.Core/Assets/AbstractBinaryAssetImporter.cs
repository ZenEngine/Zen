


namespace ZenEditor.Core.Assets
{
    public abstract class AbstractBinaryAssetImporter : AbstractAssetImporter, IBinaryAssetImporter
    {
        public abstract IEnumerable<IAsset> Import(ReadOnlySpan<byte> buffer);
    }
}
