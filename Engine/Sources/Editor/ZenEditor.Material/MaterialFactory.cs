using ZenEditor.Core.Assets;

namespace ZenEditor.Material
{
    /// <summary>空の Material アセットを新規作成する("New > Material")。</summary>
    public sealed class MaterialFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new MaterialAsset();
    }

    /// <summary>空の Material Instance を新規作成する。親は作成後に設定する(未設定のままでは cook が失敗する)。</summary>
    public sealed class MaterialInstanceFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new MaterialInstanceAsset();
    }
}
