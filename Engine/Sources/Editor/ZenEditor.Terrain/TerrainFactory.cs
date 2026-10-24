namespace ZenEditor.Core.Assets
{
    /// <summary>"New Asset → Terrain"。空の地形(ハイトマップ未取り込み)を作る。取り込みは <see cref="TerrainSourceImport"/>。</summary>
    public sealed class TerrainFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new TerrainAsset();
    }
}
