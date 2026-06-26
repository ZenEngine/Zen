using System;

namespace ZenEditor.Core.Assets
{
    internal sealed class TextureCooker : AssetCooker<TextureAsset>
    {
        public TextureCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(TextureAsset asset, AssetCookContext context) =>
            throw new NotImplementedException();
    }
}
