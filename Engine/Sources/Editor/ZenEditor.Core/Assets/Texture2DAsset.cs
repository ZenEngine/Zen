
namespace ZenEditor.Core.Assets
{
    // wire 型 ID を明示して C++ ランタイム(kTexture2DAssetTypeId)と一致させる。'TEX2'。
    [AssetType(0x32584554u)]
    public class Texture2DAsset : TextureAsset
    {
    }
}
