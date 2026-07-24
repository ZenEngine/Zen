namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// HDR 環境マップ(equirect .hdr/.exr)を <see cref="TextureCubeAsset"/> へインポートする。
    /// 無状態・ヘッドレス。C# はデコードせず、元ファイルのバイト列をそのまま source bulk として保持する
    /// (デコード+cube 化は cook 側 native = Zen-TextureCooker --cube)。
    /// </summary>
    public sealed class TextureCubeImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".hdr", ".exr"];

        public override object? CreateDefaultOptions() => null;

        public override AssetImportResult Import(AssetImportContext context)
        {
            byte[] fileBytes;
            try
            {
                fileBytes = File.ReadAllBytes(context.SourcePath);
            }
            catch (IOException ex)
            {
                return AssetImportResult.Fail($"Failed to read '{context.SourcePath}': {ex.Message}");
            }
            if (fileBytes.Length < 4)
            {
                return AssetImportResult.Fail($"File too small: {context.SourcePath}");
            }

            // 形式はマジックで検証する(拡張子偽装や壊れたファイルを import 時点で弾く。fail-loud)。
            bool isExr = fileBytes[0] == 0x76 && fileBytes[1] == 0x2F && fileBytes[2] == 0x31 && fileBytes[3] == 0x01;
            bool isHdr = fileBytes[0] == (byte)'#' && fileBytes[1] == (byte)'?';
            if (!isExr && !isHdr)
            {
                return AssetImportResult.Fail($"Not a Radiance .hdr / OpenEXR .exr file: {context.SourcePath}");
            }

            var cube = new TextureCubeAsset
            {
                Name = Path.GetFileNameWithoutExtension(context.SourcePath),
                SourceFormat = isExr ? TextureCubeSourceFormat.ExrFile : TextureCubeSourceFormat.HdrFile,
                SourceFile = new AssetBulkData(fileBytes),
            };
            return AssetImportResult.Ok(cube);
        }
    }
}
