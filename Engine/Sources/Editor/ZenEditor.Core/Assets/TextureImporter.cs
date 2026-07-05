using ZenEditor.Image;

namespace ZenEditor.Core.Assets
{
    /// <summary>画像ファイル(TGA/PNG)を <see cref="Texture2DAsset"/> へインポートする。無状態・ヘッドレス。</summary>
    public sealed class TextureImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".tga", ".png"];

        public override object? CreateDefaultOptions() => new TextureImportOptions();

        public override AssetImportResult Import(AssetImportContext context)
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

            bool isPng = string.Equals(Path.GetExtension(context.SourcePath), ".png", StringComparison.OrdinalIgnoreCase);
            bool decoded = isPng
                ? PngDecoder.TryDecode(fileBytes, out DecodedImage? image)
                : TgaDecoder.TryDecode(fileBytes, out image);
            if (!decoded || image is null)
            {
                return AssetImportResult.Fail($"Invalid or unsupported {(isPng ? "PNG" : "TGA")}: {context.SourcePath}");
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
