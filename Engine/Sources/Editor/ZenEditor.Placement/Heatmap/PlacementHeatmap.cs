using System;
using System.Buffers.Binary;
using ZenEditor.Image;

namespace ZenEditor.Placement.Heatmap
{
    /// <summary>
    /// viability ヒートマップ(Docs/Design/ProceduralLandscape.md §8「バイオームエディタ」)の raw ⇄ 画像。
    /// raw = 焼きホストの <c>ZenPlacementHeatmap</c> が書く <c>u32 w, u32 h, u16[w×h]</c>(行優先 z 外側。0 = 不可 … 65535 = 1.0)。
    /// 色は固定ランプ(0 = 透明に近い青 → 緑 → 黄 → 赤)。真上地図には半透明で重ねる。
    /// </summary>
    public static class PlacementHeatmap
    {
        /// <summary>既定の粗さ = 1 セクタ(128 m)あたり 32 テクセル = 4 m。</summary>
        public const uint DefaultTexelsPerSector = 32;

        /// <summary>raw(u32 w, u32 h, u16[w×h])を解く。壊れていれば false。</summary>
        public static bool TryReadRaw(ReadOnlySpan<byte> raw, out int width, out int height, out ushort[] values)
        {
            width = 0;
            height = 0;
            values = Array.Empty<ushort>();
            if (raw.Length < 8)
            {
                return false;
            }
            uint w = BinaryPrimitives.ReadUInt32LittleEndian(raw);
            uint h = BinaryPrimitives.ReadUInt32LittleEndian(raw[4..]);
            if (w == 0 || h == 0 || w > 1 << 16 || h > 1 << 16)
            {
                return false;
            }
            long count = (long)w * h;
            if (raw.Length < 8 + count * 2)
            {
                return false;
            }
            values = new ushort[count];
            for (long i = 0; i < count; i++)
            {
                values[i] = BinaryPrimitives.ReadUInt16LittleEndian(raw.Slice((int)(8 + i * 2), 2));
            }
            width = (int)w;
            height = (int)h;
            return true;
        }

        /// <summary>raw を書く(テストの合成入力用。native と同じレイアウト)。</summary>
        public static byte[] WriteRaw(int width, int height, ReadOnlySpan<ushort> values)
        {
            if (values.Length < width * height) throw new ArgumentException("value count", nameof(values));
            var bytes = new byte[8 + width * height * 2];
            BinaryPrimitives.WriteUInt32LittleEndian(bytes, (uint)width);
            BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(4), (uint)height);
            for (int i = 0; i < width * height; i++)
            {
                BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(8 + i * 2), values[i]);
            }
            return bytes;
        }

        /// <summary>viability(0..65535)→ RGBA(ランプ)。alpha = 全体の不透明度(0..255)。0 のテクセルは alpha/4 に落として「不可」を透かす。</summary>
        public static byte[] ToRgba(ReadOnlySpan<ushort> values, int width, int height, byte alpha = 255)
        {
            var rgba = new byte[width * height * 4];
            for (int i = 0; i < width * height; i++)
            {
                (byte r, byte g, byte b) = Ramp(values[i]);
                rgba[i * 4 + 0] = r;
                rgba[i * 4 + 1] = g;
                rgba[i * 4 + 2] = b;
                rgba[i * 4 + 3] = values[i] == 0 ? (byte)(alpha / 4) : alpha;
            }
            return rgba;
        }

        /// <summary>固定カラーランプ: 青(0)→ シアン → 緑(0.5)→ 黄 → 赤(1)。</summary>
        public static (byte R, byte G, byte B) Ramp(ushort value)
        {
            double t = value / 65535.0;
            // 4 区間の区分線形。
            double r, g, b;
            if (t < 0.25) { double u = t / 0.25; r = 0; g = u; b = 1; }
            else if (t < 0.5) { double u = (t - 0.25) / 0.25; r = 0; g = 1; b = 1 - u; }
            else if (t < 0.75) { double u = (t - 0.5) / 0.25; r = u; g = 1; b = 0; }
            else { double u = (t - 0.75) / 0.25; r = 1; g = 1 - u; b = 0; }
            return ((byte)Math.Round(r * 255), (byte)Math.Round(g * 255), (byte)Math.Round(b * 255));
        }

        /// <summary>raw → PNG(不透明。ビューア確認用)。</summary>
        public static byte[] RawToPng(ReadOnlySpan<byte> raw)
        {
            if (!TryReadRaw(raw, out int w, out int h, out ushort[] values))
            {
                throw new InvalidOperationException("heatmap raw is malformed");
            }
            return PngEncoder.EncodeRgba(ToRgba(values, w, h), w, h);
        }
    }
}
