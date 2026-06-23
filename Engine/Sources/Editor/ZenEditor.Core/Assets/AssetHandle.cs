
namespace ZenEditor.Core.Assets
{
    public readonly record struct AssetHandle
    {
        public AssetId Id { get; }

        public AssetHandle(AssetId id)
        {
            Id = id;
        }
    }

    public readonly record struct AssetHandle<T> where T : IAsset
    {
        public AssetId Id { get; }

        public AssetHandle(AssetId id)
        {
            Id = id;
        }

        public AssetHandle(AssetHandle handle)
            : this(handle.Id)
        {
        }

        public AssetHandle Untyped => new(Id);
    }
}
