
namespace ZenEditor.Core.Assets
{
    public enum TextureAddress
    {

    }

    public class TextureAsset : IAsset
    {
        public virtual AssetTypeId Type => new("Texture2D");

        public TextureSource Source { get; } = new();
    }
}
