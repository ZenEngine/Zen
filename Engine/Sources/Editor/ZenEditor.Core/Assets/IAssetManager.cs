namespace ZenEditor.Core.Assets
{
    public interface IAssetManager
    {
        AssetHandle<T> Register<T>(AssetId id, T asset) where T : IAsset;

        bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : IAsset;

        T Get<T>(AssetHandle<T> handle) where T : IAsset;

        bool TryGetUntyped(AssetHandle handle, out IAsset asset);
    }
}
