namespace ZenEditor.Core.Assets
{
    public sealed class AssetCookContext
    {
        public required IAsset Asset { get; init; }

        public AssetId AssetId { get; init; } = AssetId.Empty;

        public string? VirtualPath { get; init; }

        public string? AssetFilePath { get; init; }

        public string? OutputDirectory { get; init; }

        public object? Options { get; init; }
    }

    public sealed class AssetCookResult
    {
        public string RuntimeResourceType { get; init; } = string.Empty;

        public byte[] Payload { get; init; } = Array.Empty<byte>();

        public IReadOnlyList<string> Errors { get; init; } = Array.Empty<string>();

        public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();

        public bool Success => Errors.Count == 0;

        public static AssetCookResult Ok(string runtimeResourceType, byte[] payload) =>
            new() { RuntimeResourceType = runtimeResourceType, Payload = payload };

        public static AssetCookResult Ok(string runtimeResourceType, byte[] payload, params string[] warnings) =>
            new() { RuntimeResourceType = runtimeResourceType, Payload = payload, Warnings = warnings };

        public static AssetCookResult Fail(params string[] errors) =>
            new() { Errors = errors };

        public AssetCookResult WithWarnings(params string[] warnings) =>
            new()
            {
                RuntimeResourceType = RuntimeResourceType,
                Payload = Payload,
                Errors = Errors,
                Warnings = warnings,
            };
    }

    public interface IAssetCooker
    {
        Type AssetType { get; }

        string RuntimeResourceType { get; }

        object? CreateDefaultOptions();

        AssetCookResult Cook(AssetCookContext context);
    }

    public interface IAssetCooker<TAsset> : IAssetCooker
        where TAsset : IAsset
    {
        AssetCookResult Cook(TAsset asset, AssetCookContext context);
    }

    public abstract class AssetCooker<TAsset> : IAssetCooker<TAsset>
        where TAsset : IAsset
    {
        public Type AssetType => typeof(TAsset);

        public abstract string RuntimeResourceType { get; }

        public virtual object? CreateDefaultOptions() => null;

        public AssetCookResult Cook(AssetCookContext context)
        {
            if (context.Asset is not TAsset asset)
            {
                return AssetCookResult.Fail(
                    $"Cooker for {typeof(TAsset).Name} cannot cook {context.Asset.GetType().Name}.");
            }
            return Cook(asset, context);
        }

        public abstract AssetCookResult Cook(TAsset asset, AssetCookContext context);
    }
}
