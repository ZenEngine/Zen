using ZenEditor.Image;

namespace ZenEditor.Core.Assets
{
    /// <summary>画像ファイル(PNG/TGA)を <see cref="Texture2DAsset"/> へインポートする。無状態・ヘッドレス。</summary>
    public sealed class TextureImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".png", ".tga"];

        public override object? CreateDefaultOptions() => new TextureImportOptions();

        protected override AssetImportResult Import(AssetImportContext context)
        {
            // path-first: 重い decode/圧縮(フル decode・mip・BC7)は cook 側の native に寄せ、
            // import は軽量メタ(妥当性 + 寸法)だけ読む。フル decode はしない。
            string ext = Path.GetExtension(context.SourcePath).ToLowerInvariant();

            if (ext == ".tga" && !TryValidateTga(context.SourcePath, out string error))
            {
                return AssetImportResult.Fail(error);
            }

            var texture = new Texture2DAsset
            {
                Name = Path.GetFileNameWithoutExtension(context.SourcePath),
                SourceData = new TextureSourceData
                {
                    SourceExtension = ext,
                    EncodedImage = new AssetBulkData(File.ReadAllBytes(context.SourcePath)),
                },
            };
            return AssetImportResult.Ok(texture);
        }

        // ヘッダ(18B)だけ読んで TGA として妥当か確認する(フル decode は cook で native が行う)。
        private static bool TryValidateTga(string path, out string error)
        {
            error = string.Empty;
            try
            {
                using FileStream stream = File.OpenRead(path);
                Span<byte> header = stackalloc byte[18];
                if (stream.ReadAtLeast(header, header.Length, throwOnEndOfStream: false) < header.Length
                    || !TgaDecoder.TryReadInfo(header, out _))
                {
                    error = $"Invalid TGA: {path}";
                    return false;
                }
                return true;
            }
            catch (IOException ex)
            {
                error = $"Failed to read '{path}': {ex.Message}";
                return false;
            }
        }
    }

    /// <summary>テクスチャインポート設定(reflected。Detail Panel で編集する想定)。</summary>
    public sealed class TextureImportOptions
    {
        public bool GenerateMips { get; set; } = true;
        public bool SRGB { get; set; } = true;
    }
}
