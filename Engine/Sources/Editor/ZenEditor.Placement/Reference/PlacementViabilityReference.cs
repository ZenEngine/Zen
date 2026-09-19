// viability 式の C# 参照実装(native <c>PlacementViability.cpp</c> + <c>PlacementGeometry.cpp</c> の
// PlacementSampleWorldData を逐語的に移植)。テストは「native CPU 決定実装 == この参照」を厳密一致で見る(§5.3)。
// このファイルは int/long/uint/ulong だけで閉じる(float/double 禁止 = 決定経路。§6.2)。
using System;
using System.Collections.Generic;

namespace ZenEditor.Placement.Reference
{
    /// <summary>1 層の整数テクセル場(native PlacementWorldDataLayerView)。行優先 z 外側、境界共有格子。</summary>
    public interface IPlacementWorldDataLayerReference
    {
        int Width { get; }
        int Height { get; }
        /// <summary>1 セクタ(128 m)あたりのテクセル数(0.5 m 層 = 256、1 m = 128、…)。0 = 層なし扱い。</summary>
        int TexelsPerSector { get; }
        /// <summary>1 = u8 / 2 = u16。</summary>
        int BytesPerTexel { get; }
        /// <summary>生テクセル(範囲内前提。clamp は呼び手)。</summary>
        uint LoadRaw(int tx, int tz);
    }

    /// <summary>地形全体の WorldData(native PlacementWorldDataView)。層が無ければ null。</summary>
    public interface IPlacementWorldDataReference
    {
        /// <summary>Height u16 → m: offset + u16/65535 × scale(Q16.16)。</summary>
        int HeightOffset { get; }
        int HeightScale { get; }
        IPlacementWorldDataLayerReference? GetLayer(PlacementWorldDataLayer layer);
    }

    /// <summary>配列で持つ 1 層(u8 か u16 のどちらか)。</summary>
    public sealed class PlacementWorldDataLayerArray : IPlacementWorldDataLayerReference
    {
        private readonly byte[]? _u8;
        private readonly ushort[]? _u16;

        public PlacementWorldDataLayerArray(int width, int height, int texelsPerSector, byte[] texels)
        {
            if (texels.Length < width * height) throw new ArgumentException("texel count", nameof(texels));
            Width = width; Height = height; TexelsPerSector = texelsPerSector; _u8 = texels;
        }

        public PlacementWorldDataLayerArray(int width, int height, int texelsPerSector, ushort[] texels)
        {
            if (texels.Length < width * height) throw new ArgumentException("texel count", nameof(texels));
            Width = width; Height = height; TexelsPerSector = texelsPerSector; _u16 = texels;
        }

        public int Width { get; }
        public int Height { get; }
        public int TexelsPerSector { get; }
        public int BytesPerTexel => _u16 != null ? 2 : 1;

        public uint LoadRaw(int tx, int tz)
        {
            int index = tz * Width + tx;
            return _u16 != null ? _u16[index] : _u8![index];
        }
    }

    /// <summary>層の辞書で持つ WorldData(テスト・エディタのヒートマップ用)。</summary>
    public sealed class PlacementWorldDataArrays : IPlacementWorldDataReference
    {
        private readonly IPlacementWorldDataLayerReference?[] _layers = new IPlacementWorldDataLayerReference?[(int)PlacementWorldDataLayer.None];

        public int HeightOffset { get; set; }
        public int HeightScale { get; set; } = PlacementFixed.One;

        public void SetLayer(PlacementWorldDataLayer layer, IPlacementWorldDataLayerReference? view)
        {
            if (layer >= PlacementWorldDataLayer.None) throw new ArgumentOutOfRangeException(nameof(layer));
            _layers[(int)layer] = view;
        }

        public IPlacementWorldDataLayerReference? GetLayer(PlacementWorldDataLayer layer) =>
            layer >= PlacementWorldDataLayer.None ? null : _layers[(int)layer];
    }

    /// <summary>1 候補の評価入力(native PlacementViabilityContext)。</summary>
    public struct PlacementViabilityContext
    {
        public IPlacementWorldDataReference? WorldData;
        /// <summary>地形原点基準 m(Q16.16)。</summary>
        public int X;
        public int Z;
        /// <summary>m(根 = 0)。</summary>
        public int ParentDistance;
        public int BiomeWeight;
        public uint NoiseSeed;

        public static PlacementViabilityContext Default => new() { BiomeWeight = PlacementFixed.One };
    }

    /// <summary>命令列の評価・検証・ハッシュ・WorldData 双一次(native と同じ順序・同じ丸め)。</summary>
    public static class PlacementViabilityReference
    {
        public const int SectorMeters = 128;
        public const int SectorFixed = SectorMeters << PlacementFixed.Shift;
        public const int LayerCount = (int)PlacementWorldDataLayer.None;

        /// <summary>層の 1 テクセルあたりの m(Q16.16)。</summary>
        private static int TexelMeters(IPlacementWorldDataLayerReference layer) =>
            layer.TexelsPerSector == 0 ? PlacementFixed.One : PlacementFixed.Div(SectorFixed, PlacementFixed.FromInt(layer.TexelsPerSector));

        private static int ClampI(int v, int lo, int hi) => v < lo ? lo : (v > hi ? hi : v);

        /// <summary>整数テクセル(clamp)。層なしは false。</summary>
        public static bool LoadTexel(IPlacementWorldDataReference view, PlacementWorldDataLayer layerId, int tx, int tz, out uint value)
        {
            value = 0;
            IPlacementWorldDataLayerReference? layer = view.GetLayer(layerId);
            if (layer == null || layer.Width == 0 || layer.Height == 0)
            {
                return false;
            }
            int cx = ClampI(tx, 0, layer.Width - 1);
            int cz = ClampI(tz, 0, layer.Height - 1);
            value = layer.LoadRaw(cx, cz);
            return true;
        }

        /// <summary>固定小数双一次(PlacementGeometry.cpp PlacementSampleWorldData)。x, z = m(Q16.16)。</summary>
        public static bool SampleWorldData(IPlacementWorldDataReference view, PlacementWorldDataLayer layerId, int x, int z, out int outValue)
        {
            outValue = 0;
            IPlacementWorldDataLayerReference? layer = view.GetLayer(layerId);
            if (layer == null || layer.Width == 0 || layer.Height == 0 || layer.TexelsPerSector == 0)
            {
                return false;
            }
            // テクセル座標(Q16.16)= m / (m/テクセル)。テクセル中心 = 整数座標(境界共有格子)。
            int texelM = TexelMeters(layer);
            int fx = PlacementFixed.Div(x, texelM), fz = PlacementFixed.Div(z, texelM);
            int ix = PlacementFixed.Floor(fx), iz = PlacementFixed.Floor(fz);
            int tx = PlacementFixed.Frac(fx), tz = PlacementFixed.Frac(fz);
            LoadTexel(view, layerId, ix, iz, out uint v00);
            LoadTexel(view, layerId, ix + 1, iz, out uint v10);
            LoadTexel(view, layerId, ix, iz + 1, out uint v01);
            LoadTexel(view, layerId, ix + 1, iz + 1, out uint v11);
            int maxValue = layer.BytesPerTexel == 2 ? 65535 : 255;
            // 正規化: raw/max を Q16.16 へ(raw << 16 / max)
            int top = PlacementFixed.Lerp(Norm(v00, maxValue), Norm(v10, maxValue), tx);
            int bottom = PlacementFixed.Lerp(Norm(v01, maxValue), Norm(v11, maxValue), tx);
            int value = PlacementFixed.Lerp(top, bottom, tz);
            if (layerId == PlacementWorldDataLayer.Height)
            {
                value = unchecked(view.HeightOffset + PlacementFixed.Mul(value, view.HeightScale));
            }
            outValue = value;
            return true;
        }

        private static int Norm(uint raw, int maxValue) => unchecked((int)(((long)raw << PlacementFixed.Shift) / maxValue));

        private static int EvalCurve(List<int> points, uint first, uint count, int x)
        {
            if (count == 0 || first + count * 2 > (uint)points.Count)
            {
                return 0;
            }
            if (x <= points[(int)first])
            {
                return points[(int)first + 1];
            }
            uint last = first + (count - 1) * 2;
            if (x >= points[(int)last])
            {
                return points[(int)last + 1];
            }
            for (uint i = 1; i < count; ++i)
            {
                int p = (int)(first + i * 2);
                if (x <= points[p])
                {
                    int x0 = points[p - 2], y0 = points[p - 1], x1 = points[p], y1 = points[p + 1];
                    return PlacementFixed.Lerp(y0, y1, PlacementFixed.InverseLerp(x, x0, x1));
                }
            }
            return points[(int)last + 1];
        }

        /// <summary>命令列の静的検証(レジスタ index・層・曲線範囲・Output の有無)。空 = 有効。</summary>
        public static bool Validate(PlacementProgram program)
        {
            bool hasOutput = program.Instructions.Count == 0;
            foreach (PlacementInstruction i in program.Instructions)
            {
                if (i.Dst >= PlacementProgram.RegisterCount || i.A >= PlacementProgram.RegisterCount
                    || i.B >= PlacementProgram.RegisterCount || i.C >= PlacementProgram.RegisterCount)
                {
                    return false;
                }
                if (i.Op == PlacementOpCode.WorldData && i.Layer >= LayerCount)
                {
                    return false;
                }
                if (i.Op == PlacementOpCode.Curve)
                {
                    uint first = unchecked((uint)i.P0), count = unchecked((uint)i.P1);
                    if (count == 0 || count > PlacementProgram.MaxCurvePoints || first + count * 2 > (uint)program.CurvePoints.Count)
                    {
                        return false;
                    }
                }
                if (i.Op == PlacementOpCode.Output)
                {
                    hasOutput = true;
                }
                if ((byte)i.Op > (byte)PlacementOpCode.Output)
                {
                    return false;
                }
            }
            return hasOutput;
        }

        /// <summary>評価(0..65535)。命令列が空 = 65535。不正命令は 0。</summary>
        public static ushort Evaluate(PlacementProgram program, in PlacementViabilityContext ctx)
        {
            if (program.Instructions.Count == 0)
            {
                return (ushort)65535;
            }
            Span<int> regs = stackalloc int[PlacementProgram.RegisterCount];
            regs.Clear();
            int output = 0;
            bool produced = false;
            foreach (PlacementInstruction i in program.Instructions)
            {
                if (i.Dst >= PlacementProgram.RegisterCount || i.A >= PlacementProgram.RegisterCount
                    || i.B >= PlacementProgram.RegisterCount || i.C >= PlacementProgram.RegisterCount)
                {
                    return 0;
                }
                int a = regs[i.A], b = regs[i.B], c = regs[i.C];
                int r;
                switch (i.Op)
                {
                    case PlacementOpCode.Const: r = i.P0; break;
                    case PlacementOpCode.WorldData:
                        if (ctx.WorldData == null || i.Layer >= LayerCount
                            || !SampleWorldData(ctx.WorldData, (PlacementWorldDataLayer)i.Layer, ctx.X, ctx.Z, out r))
                        {
                            r = 0;
                        }
                        break;
                    case PlacementOpCode.Range:
                    {
                        // [p0, p1] で 1、外側は p2 幅で smoothstep 減衰。
                        int lo = i.P0, hi = i.P1, w = i.P2;
                        if (a >= lo && a <= hi)
                        {
                            r = PlacementFixed.One;
                        }
                        else if (w <= 0)
                        {
                            r = 0;
                        }
                        else if (a < lo)
                        {
                            r = PlacementFixed.Smoothstep(PlacementFixed.InverseLerp(a, unchecked(lo - w), lo));
                        }
                        else
                        {
                            r = PlacementFixed.Smoothstep(PlacementFixed.InverseLerp(a, unchecked(hi + w), hi));
                        }
                        break;
                    }
                    case PlacementOpCode.Curve:
                        r = EvalCurve(program.CurvePoints, unchecked((uint)i.P0), unchecked((uint)i.P1), a);
                        break;
                    case PlacementOpCode.Noise:
                        r = PlacementHash.ValueNoise(PlacementFixed.Mul(ctx.X, i.P0), PlacementFixed.Mul(ctx.Z, i.P0),
                            unchecked(ctx.NoiseSeed + (uint)i.P1));
                        break;
                    case PlacementOpCode.ParentDistance: r = ctx.ParentDistance; break;
                    case PlacementOpCode.BiomeWeight: r = ctx.BiomeWeight; break;
                    case PlacementOpCode.Mul: r = PlacementFixed.Mul(a, b); break;
                    case PlacementOpCode.Add: r = unchecked(a + b); break;
                    case PlacementOpCode.Max: r = PlacementFixed.MaxOf(a, b); break;
                    case PlacementOpCode.Min: r = PlacementFixed.MinOf(a, b); break;
                    case PlacementOpCode.Lerp: r = PlacementFixed.Lerp(a, b, c); break;
                    case PlacementOpCode.Remap: r = PlacementFixed.Lerp(i.P2, i.P3, PlacementFixed.InverseLerp(a, i.P0, i.P1)); break;
                    case PlacementOpCode.Invert: r = PlacementFixed.One - a; break;
                    case PlacementOpCode.Smoothstep: r = PlacementFixed.Smoothstep(PlacementFixed.InverseLerp(a, i.P0, i.P1)); break;
                    case PlacementOpCode.Threshold: r = a >= i.P0 ? PlacementFixed.One : 0; break;
                    case PlacementOpCode.Output:
                        output = PlacementFixed.Saturate(a);
                        produced = true;
                        r = 0;
                        break;
                    default:
                        return 0;
                }
                if (i.Op != PlacementOpCode.Output)
                {
                    regs[i.Dst] = r;
                }
            }
            return produced ? PlacementFixed.ToU16Norm(output) : (ushort)0;
        }

        /// <summary>命令列のハッシュ(dirty 判定用。native HashPlacementViabilityProgram と同値)。</summary>
        public static ulong Hash(PlacementProgram program)
        {
            ulong h = PlacementHash.Mix64(0x5041434Ful);
            foreach (PlacementInstruction i in program.Instructions)
            {
                h = PlacementHash.HashCombine(h, ((ulong)(byte)i.Op << 40) | ((ulong)i.Dst << 32)
                    | ((ulong)i.A << 24) | ((ulong)i.B << 16) | ((ulong)i.C << 8) | i.Layer);
                h = PlacementHash.HashCombine(h, unchecked((uint)i.P0));
                h = PlacementHash.HashCombine(h, unchecked((uint)i.P1));
                h = PlacementHash.HashCombine(h, unchecked((uint)i.P2));
                h = PlacementHash.HashCombine(h, unchecked((uint)i.P3));
            }
            foreach (int p in program.CurvePoints)
            {
                h = PlacementHash.HashCombine(h, unchecked((uint)p));
            }
            return h;
        }
    }
}
