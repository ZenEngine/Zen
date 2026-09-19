using System.ComponentModel;
using ZenEditor.Image;

namespace ZenEditor.Core.Assets
{
    /// <summary>HDR 画像(.hdr/.exr)の取り込み先。</summary>
    public enum HdrImportTarget
    {
        /// <summary>equirect パノラマ → キューブ環境マップ(既定。従来の挙動)。</summary>
        Cubemap,

        /// <summary>平面テクスチャ。ソースは RGBA32F のまま保持し、cook が BC6H へ焼く。</summary>
        Texture2D,
    }

    /// <summary>HDR 画像(.hdr/.exr)のインポート設定。</summary>
    public sealed class HdrImportOptions
    {
        [DisplayName("Import As")]
        [Category("Texture")]
        [Description("Cubemap = equirect パノラマをキューブ環境マップへ。Texture2D = 平面 HDR テクスチャ(BC6H)")]
        public HdrImportTarget ImportAs { get; set; } = HdrImportTarget.Cubemap;
    }

    /// <summary>
    /// HDR 画像(.hdr/.exr)を <see cref="TextureCubeAsset"/> または <see cref="Texture2DAsset"/> へ
    /// インポートする。無状態・ヘッドレス。
    /// <para>
    /// キューブ(既定): C# はデコードせず、元ファイルのバイト列をそのまま source bulk として保持する
    /// (デコード+cube 化は cook 側 native = Zen-TextureCooker --cube)。
    /// </para>
    /// <para>
    /// 2D: ソースピクセルが必要なので、native デコーダ(--decode-image)で RGBA32F へ展開して保持する。
    /// float のまま保つのが肝で、ここで 8bit へ落とすと cook 側の BC6H に届かなくなる。
    /// </para>
    /// <para>
    /// .hdr/.exr を扱うインポータは<b>これ 1 つ</b>。拡張子を 2 つのインポータが名乗ると、
    /// どちらが勝つかが登録順に依存して不安定になる(レジストリは優先度→登録順の先勝ち)。
    /// </para>
    /// </summary>
    public sealed class TextureCubeImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".hdr", ".exr"];

        public override object? CreateDefaultOptions() => new HdrImportOptions();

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

            var options = context.Options as HdrImportOptions;
            if (options?.ImportAs == HdrImportTarget.Texture2D)
            {
                return ImportAsTexture2D(context);
            }

            var cube = new TextureCubeAsset
            {
                Name = Path.GetFileNameWithoutExtension(context.SourcePath),
                SourceFormat = isExr ? TextureCubeSourceFormat.ExrFile : TextureCubeSourceFormat.HdrFile,
                SourceFile = new AssetBulkData(fileBytes),
            };
            return AssetImportResult.Ok(cube);
        }

        /// <summary>平面 HDR テクスチャとして取り込む(RGBA32F ソース + 役割 HDR = cook は BC6H)。</summary>
        private static AssetImportResult ImportAsTexture2D(AssetImportContext context)
        {
            if (!HdrSourceDecoder.TryDecode(context.SourcePath, out int width, out int height,
                    out byte[] pixels, out string error))
            {
                return AssetImportResult.Fail(error);
            }

            var texture = new Texture2DAsset
            {
                Name = Path.GetFileNameWithoutExtension(context.SourcePath),
                Compression = TextureCompression.HDR,
                SourceData = new TextureSourceData
                {
                    Width = width,
                    Height = height,
                    Format = TextureSourceFormat.RGBA32F,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            return AssetImportResult.Ok(texture);
        }
    }
}
