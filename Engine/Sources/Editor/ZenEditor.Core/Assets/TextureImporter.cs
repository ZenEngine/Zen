using ZenEditor.Image;

namespace ZenEditor.Core.Assets
{
    /// <summary>画像ファイル(TGA)を <see cref="Texture2DAsset"/> へインポートする。無状態・ヘッドレス。</summary>
    public sealed class TextureImporter : AbstractAssetImporter
    {
        // TODO: PNG はデコーダ実装後に追加する(現状 TGA デコーダのみ)。
        protected override IReadOnlyList<string> SupportedExtensions => [".tga"];

        public override object? CreateDefaultOptions() => new TextureImportOptions();

        protected override AssetImportResult Import(AssetImportContext context)
        {
            // UE の "source build" 風: import で元ファイルを 1 回デコードして正規化ピクセル(RGBA8)を保持。
            // 元コンテナ(.tga)は保存しない。BC7/mip 等の重い派生は cook 側 native が source から生成する。
            byte[] fileBytes;
            try
            {
                fileBytes = File.ReadAllBytes(context.SourcePath);
            }
            catch (IOException ex)
            {
                return AssetImportResult.Fail($"Failed to read '{context.SourcePath}': {ex.Message}");
            }

            if (!TgaDecoder.TryDecode(fileBytes, out DecodedImage? image) || image is null)
            {
                return AssetImportResult.Fail($"Invalid or unsupported TGA: {context.SourcePath}");
            }

            var texture = new Texture2DAsset
            {
                Name = Path.GetFileNameWithoutExtension(context.SourcePath),
                SourceData = new TextureSourceData
                {
                    Width = image.Width,
                    Height = image.Height,
                    Format = TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(image.Pixels),
                },
            };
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
