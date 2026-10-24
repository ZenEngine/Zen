using System;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Reference;

namespace ZenEditor.Placement.Compile
{
    /// <summary>設計値(float)→ Q16.16 の量子化。丸めは native テスト側の <c>F()</c>(lround(v × 65536))と同じ = 最近接・半分は 0 から遠い側。</summary>
    public static class PlacementQuantize
    {
        public static int ToFixed(float v)
        {
            float scaled = v * 65536.0f; // 2 の冪倍 = float で誤差なし
            double rounded = Math.Round((double)scaled, MidpointRounding.AwayFromZero);
            if (rounded >= int.MaxValue) return int.MaxValue;
            if (rounded <= int.MinValue) return int.MinValue;
            return (int)rounded;
        }

        public static float ToFloat(int fixedValue) => fixedValue / 65536.0f;

        /// <summary>u8/u16 へのクランプ付き変換(モデルは int で持つ)。</summary>
        public static byte ToU8(int v) => (byte)Math.Clamp(v, 0, 255);
        public static ushort ToU16(int v) => (ushort)Math.Clamp(v, 0, 65535);
    }

    /// <summary>
    /// 組み込みプリセット(傾斜 × 高度 × 密度)を命令列へ。native <c>BuildPresetPlacementViability</c> と
    /// **同じ命令列**を出す(レジスタ番号・順序・パラメータまで)。C# プリセット == native プリセットのゲート。
    /// </summary>
    public static class PlacementProgramQuantizer
    {
        public static PlacementProgram Quantize(PlacementPresetViability preset)
        {
            var p = new PlacementProgram();
            // r0 = slope(0..1) × 90 → 度
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.WorldData, Dst: 0, Layer: (byte)PlacementWorldDataLayer.Slope));
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.Remap, Dst: 0, A: 0,
                P0: 0, P1: PlacementFixed.One, P2: 0, P3: PlacementFixed.FromInt(90)));
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.Range, Dst: 1, A: 0,
                P0: PlacementQuantize.ToFixed(preset.SlopeMinDeg), P1: PlacementQuantize.ToFixed(preset.SlopeMaxDeg),
                P2: PlacementQuantize.ToFixed(preset.SlopeFalloffDeg)));
            // r2 = height(m) → range
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.WorldData, Dst: 2, Layer: (byte)PlacementWorldDataLayer.Height));
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.Range, Dst: 3, A: 2,
                P0: PlacementQuantize.ToFixed(preset.HeightMin), P1: PlacementQuantize.ToFixed(preset.HeightMax),
                P2: PlacementQuantize.ToFixed(preset.HeightFalloff)));
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.Mul, Dst: 4, A: 1, B: 3));
            byte result = 4;
            if (preset.DensityLayer != PlacementWorldDataLayer.None)
            {
                p.Instructions.Add(new PlacementInstruction(PlacementOpCode.WorldData, Dst: 5, Layer: (byte)preset.DensityLayer));
                p.Instructions.Add(new PlacementInstruction(PlacementOpCode.Mul, Dst: 6, A: 4, B: 5));
                result = 6;
            }
            p.Instructions.Add(new PlacementInstruction(PlacementOpCode.Output, A: result));
            return p;
        }
    }
}
