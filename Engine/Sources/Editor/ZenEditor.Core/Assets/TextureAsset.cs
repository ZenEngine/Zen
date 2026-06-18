
namespace ZenEditor.Core.Assets
{
    public enum TextureAddress
    {

    }

    public class TextureAsset : IAsset
    {
        public TextureSource Source { get; } = new();
    }
}
