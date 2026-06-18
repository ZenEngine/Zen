
namespace ZenEditor.Core.Assets
{
    public sealed record AssetHandle
    {
        public string AssetPath { get; }

        public AssetHandle(string assetPath)
        {
            AssetPath = assetPath;
        }
    }
}
