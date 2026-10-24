using System.Buffers.Binary;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ハイトマップ / マテリアル ID マップのファイルを <see cref="TerrainAsset"/> へ取り込む(無状態・ヘッドレス)。
    /// エディタの「Import Heightmap…」と CLI の <c>terrain.import-heightmap</c> が共有する唯一の実装。
    /// C# はデコードしない: 形式をマジックで判定し、寸法だけヘッダ(PNG IHDR / raw の正方形逆算)から取る。
    /// EXR は寸法を C# で読まない(0 = cook 側 native が決める)。
    /// </summary>
    public static class TerrainSourceImport
    {
        public static readonly string[] HeightmapExtensions = [".exr", ".png", ".r16", ".raw"];
        public static readonly string[] MaterialIdExtensions = [".png"];

        /// <summary>ハイトマップファイルを取り込む。失敗は理由文字列(成功は null)。</summary>
        public static string? ApplyHeightmapFile(TerrainAsset asset, string path)
        {
            byte[] bytes;
            try
            {
                bytes = File.ReadAllBytes(path);
            }
            catch (IOException ex)
            {
                return $"Failed to read '{path}': {ex.Message}";
            }
            string? error = ApplyHeightmapBytes(asset, bytes, Path.GetFileName(path));
            return error;
        }

        /// <summary>バイト列版(テスト/CLI 用)。</summary>
        public static string? ApplyHeightmapBytes(TerrainAsset asset, byte[] bytes, string fileName)
        {
            if (bytes.Length < 8)
            {
                return $"File too small: {fileName}";
            }
            TerrainSourceFormat format;
            int width = 0, height = 0;
            if (IsExr(bytes))
            {
                format = TerrainSourceFormat.Exr; // 寸法は cook 側が EXR ヘッダから決める
            }
            else if (IsPng(bytes))
            {
                if (!TryReadPngHeader(bytes, out width, out height, out int bitDepth, out int colorType))
                {
                    return $"Broken PNG header: {fileName}";
                }
                if (bitDepth != 16)
                {
                    // 8bit も受けるが精度が足りない(256 段)。警告は呼び手が出す(戻り値は成功)。
                }
                _ = colorType;
                format = TerrainSourceFormat.Png16;
            }
            else
            {
                // ヘッダ無し raw 16bit(.r16/.raw)。正方形前提で寸法を逆算(非正方形は SourceWidth/Height を後から直す)。
                long samples = bytes.Length / 2;
                int side = (int)Math.Round(Math.Sqrt(samples));
                if (bytes.Length % 2 != 0 || (long)side * side != samples || side < 2)
                {
                    return $"Not EXR/PNG and not a square 16-bit raw heightmap ({bytes.Length} bytes): {fileName}";
                }
                format = TerrainSourceFormat.R16;
                width = height = side;
            }

            asset.SourceFormat = format;
            asset.SourceWidth = width;
            asset.SourceHeight = height;
            asset.SectorsX = 0; // 自動(cook がソース寸法から決める)
            asset.SectorsZ = 0;
            asset.SourceFile = new AssetBulkData(bytes);
            asset.SourceFileName = fileName;
            return null;
        }

        /// <summary>マテリアル ID マップ(PNG)を取り込む。失敗は理由文字列。</summary>
        public static string? ApplyMaterialIdFile(TerrainAsset asset, string path)
        {
            byte[] bytes;
            try
            {
                bytes = File.ReadAllBytes(path);
            }
            catch (IOException ex)
            {
                return $"Failed to read '{path}': {ex.Message}";
            }
            return ApplyMaterialIdBytes(asset, bytes, Path.GetFileName(path));
        }

        public static string? ApplyMaterialIdBytes(TerrainAsset asset, byte[] bytes, string fileName)
        {
            if (!IsPng(bytes) || !TryReadPngHeader(bytes, out int width, out int height, out _, out _))
            {
                return $"Material ID map must be a PNG: {fileName}";
            }
            if (asset.SourceWidth > 0 && asset.SourceHeight > 0 && (width != asset.SourceWidth || height != asset.SourceHeight))
            {
                return $"Material ID map size {width}x{height} does not match heightmap {asset.SourceWidth}x{asset.SourceHeight}";
            }
            asset.MaterialIdFile = new AssetBulkData(bytes);
            asset.MaterialIdFileName = fileName;
            return null;
        }

        public static bool IsExr(ReadOnlySpan<byte> bytes) =>
            bytes.Length >= 4 && bytes[0] == 0x76 && bytes[1] == 0x2F && bytes[2] == 0x31 && bytes[3] == 0x01;

        public static bool IsPng(ReadOnlySpan<byte> bytes) =>
            bytes.Length >= 8 && bytes[0] == 0x89 && bytes[1] == 0x50 && bytes[2] == 0x4E && bytes[3] == 0x47;

        /// <summary>PNG IHDR(署名直後の固定位置)から寸法/ビット深度/カラー型を読む。</summary>
        public static bool TryReadPngHeader(ReadOnlySpan<byte> bytes, out int width, out int height, out int bitDepth, out int colorType)
        {
            width = height = bitDepth = colorType = 0;
            // [8 署名][4 長さ][4 "IHDR"][4 幅][4 高さ][1 深度][1 色型]...
            if (bytes.Length < 8 + 8 + 13 || bytes[12] != (byte)'I' || bytes[13] != (byte)'H' || bytes[14] != (byte)'D' || bytes[15] != (byte)'R')
            {
                return false;
            }
            width = (int)BinaryPrimitives.ReadUInt32BigEndian(bytes.Slice(16, 4));
            height = (int)BinaryPrimitives.ReadUInt32BigEndian(bytes.Slice(20, 4));
            bitDepth = bytes[24];
            colorType = bytes[25];
            return width > 0 && height > 0;
        }
    }
}
