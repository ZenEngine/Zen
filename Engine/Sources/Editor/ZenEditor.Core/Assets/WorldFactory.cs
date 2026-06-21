namespace ZenEditor.Core.Assets
{
    /// <summary>空の World アセットを新規作成する。</summary>
    public sealed class WorldFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public IAsset Create(object? options) => new WorldAsset();
    }
}
