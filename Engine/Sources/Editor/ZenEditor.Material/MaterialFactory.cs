using ZenEditor.Core.Assets;

namespace ZenEditor.Material
{
    /// <summary>空の Material アセットを新規作成する("New > Material")。</summary>
    public sealed class MaterialFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public IAsset Create(object? options) => new MaterialAsset();
    }
}
