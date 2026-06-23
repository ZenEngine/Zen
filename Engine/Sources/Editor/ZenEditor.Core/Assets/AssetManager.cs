using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    public sealed class AssetManager : IAssetManager
    {
        private readonly Dictionary<AssetId, IAsset> _assets = new();

        public AssetHandle<T> Register<T>(AssetId id, T asset) where T : IAsset
        {
            if (!id.IsValid)
            {
                throw new ArgumentException("AssetId must be valid.", nameof(id));
            }

            _assets[id] = asset;
            return new AssetHandle<T>(id);
        }

        public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : IAsset
        {
            if (TryGetUntyped(handle.Untyped, out IAsset untyped) && untyped is T typed)
            {
                asset = typed;
                return true;
            }

            asset = default!;
            return false;
        }

        public T Get<T>(AssetHandle<T> handle) where T : IAsset
        {
            if (TryGet(handle, out T asset))
            {
                return asset;
            }

            throw new KeyNotFoundException($"Asset is not loaded or has a different type: {handle.Id}");
        }

        public bool TryGetUntyped(AssetHandle handle, out IAsset asset) =>
            _assets.TryGetValue(handle.Id, out asset!);
    }
}
