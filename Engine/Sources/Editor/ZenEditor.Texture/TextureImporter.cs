using ZenEditor.Image;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 画像ファイル(TGA/PNG/JPEG)を <see cref="Texture2DAsset"/> へインポートする。無状態・ヘッドレス。
    /// <para>
    /// ソースは<b>元ファイルの深度とチャンネル数を保つ</b>(16bit PNG は 16bit のまま、グレースケールは 1ch のまま)。
    /// 8bit 4ch へ潰すのは cook の符号化時点。ここで潰すと 16bit ハイトマップや HDR が取り込みの時点で
    /// 失われ、cook 側に BC4/BC6H を足しても届かなくなる。
    /// </para>
    /// </summary>
    public sealed class TextureImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".tga", ".png", ".jpg", ".jpeg"];

        // インポート設定は持たない(= 呼び出し側はダイアログを出さない)。テクスチャの設定は
        // インポート後にアセットの詳細パネル(Compression / sRGB / MipGen …)で編集する。
        public override object? CreateDefaultOptions() => null;

        public override AssetImportResult Import(AssetImportContext context)
        {
            // import で元ファイルを 1 回デコードしてソースピクセルを保持。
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

            string extension = Path.GetExtension(context.SourcePath).ToLowerInvariant();
            DecodedImage? image = null;
            bool decoded = extension switch
            {
                ".png" => PngDecoder.TryDecode(fileBytes, out image),
                ".jpg" or ".jpeg" => JpegDecoder.TryDecode(fileBytes, out image),
                _ => TgaDecoder.TryDecode(fileBytes, out image),
            };
            if (!decoded || image is null)
            {
                string kind = extension switch { ".png" => "PNG", ".jpg" or ".jpeg" => "JPEG", _ => "TGA" };
                return AssetImportResult.Fail($"Invalid or unsupported {kind}: {context.SourcePath}");
            }

            var texture = new Texture2DAsset
            {
                Name = Path.GetFileNameWithoutExtension(context.SourcePath),
                // 役割(圧縮)を内容から自動判定する(法線は青主体シグネチャ)。sRGB は cook 時に Compression から導出。
                Compression = LooksLikeNormalMap(image) ? TextureCompression.NormalMap : TextureCompression.BaseColor,
                SourceData = new TextureSourceData
                {
                    Width = image.Width,
                    Height = image.Height,
                    Format = image.Format,
                    Pixels = new AssetBulkData(image.Pixels),
                },
            };
            return AssetImportResult.Ok(texture);
        }

        /// <summary>
        /// 平均色から接空間ノーマルマップらしさを判定する(青が強く R/G が中央付近=概ね (128,128,255))。
        /// 色への誤判定を避けるため保守的な閾値。全ピクセルを見ず一定間隔でサンプルする。
        /// </summary>
        private static bool LooksLikeNormalMap(DecodedImage image)
        {
            // 判定は RGBA8 ビューで行う(16bit / グレースケールソースでも同じ式が使える)。
            // グレースケールは R=G=B なので、下の「青が支配的」条件には決して当たらない。
            byte[] px = image.ToRgba8();
            int pixelCount = px.Length / 4;
            if (pixelCount == 0)
            {
                return false;
            }
            int step = Math.Max(1, pixelCount / 4096); // 最大 ~4096 サンプル
            long sumR = 0, sumG = 0, sumB = 0;
            int n = 0;
            for (int i = 0; i < pixelCount; i += step)
            {
                sumR += px[i * 4 + 0];
                sumG += px[i * 4 + 1];
                sumB += px[i * 4 + 2];
                n++;
            }
            double avgR = (double)sumR / n, avgG = (double)sumG / n, avgB = (double)sumB / n;
            // 青が支配的 + R/G が中央付近(接空間法線の統計的中心)。色/空などの青は R/G が中央から外れる。
            return avgB > 190.0 && avgR is > 100.0 and < 160.0 && avgG is > 100.0 and < 160.0;
        }
    }
}
