

namespace ZenEditor.Core.Assets
{
    public class TextureImporter : AbstractBinaryAssetImporter
    {
        public override string SupportedFileExtensions => ".png";

        public override IEnumerable<IAsset> Import(ReadOnlySpan<byte> buffer)
        {
            Texture2DAsset texture = new Texture2DAsset();
            
            return new[] { texture };
        }
    }
}
