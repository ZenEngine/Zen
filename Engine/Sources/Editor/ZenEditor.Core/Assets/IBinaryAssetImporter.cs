

namespace ZenEditor.Core.Assets
{
    public interface IBinaryAssetImporter : IAssetImporter
    {
        IEnumerable<IAsset> Import(ReadOnlySpan<byte> buffer);
    }
}
