namespace ZenEditor.Core.Assets
{
    /// <summary>空の Level アセットを新規作成する。</summary>
    public sealed class LevelFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new LevelAsset();
    }
}
