

namespace ZenEditor.Core.Assets
{
    public abstract class AssetFactory<T> : IAssetFactory<T> where T : IAsset
    {
        public abstract T CreateAsset();
    }
}
