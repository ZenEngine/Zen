namespace ZenEditor.Core.Assets
{
    /// <summary>PNG をテクスチャアセットへインポートする。無状態・ヘッドレス。</summary>
    public sealed class TextureImporter : AbstractAssetImporter
    {
        public override string Name => "Texture (PNG)";
        public override int Version => 1;
        protected override IReadOnlyList<string> SupportedExtensions => [".png"];

        public override object? CreateDefaultOptions() => new TextureImportOptions();

        public override AssetImportResult Import(AssetImportContext context)
        {
            // TODO: 実際の PNG デコード + ソース格納。いまは骨組み(継ぎ目: parse → build)。
            using var stream = context.OpenRead();

            var texture = new Texture2DAsset();
            // build(中間 → アセット)はここに。options は context.Options を参照。
            return AssetImportResult.Ok(texture);
        }
    }

    /// <summary>テクスチャインポート設定(reflected。Detail Panel で編集する想定)。</summary>
    public sealed class TextureImportOptions
    {
        public bool GenerateMips { get; set; } = true;
        public bool SRGB { get; set; } = true;
    }
}
