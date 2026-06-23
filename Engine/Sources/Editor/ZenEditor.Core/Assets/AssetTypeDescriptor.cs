namespace ZenEditor.Core.Assets
{
    public sealed class AssetTypeDescriptor
    {
        public required Type Type { get; init; }

        public required string DisplayName { get; init; }

        public string? Icon { get; init; }

        public IAssetFactory? Factory { get; init; }

        public IAssetCooker? Cooker { get; init; }

        public Func<IAsset, ObjectThumbnail?>? Thumbnail { get; init; }
    }
}
