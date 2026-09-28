// viability 命令列の型(native <c>ZnPlacementCook/PlacementTypes.h</c> の PlacementOpCode/PlacementInstr/
// PlacementViabilityProgram/PlacementWorldDataLayer を鏡写し)。値・順序は wire(recipe 'PLRC')に載るので凍結。
using System;
using System.Collections.Generic;

namespace ZenEditor.Placement.Reference
{
    /// <summary>WorldData 層の並び(§4.1)。焼き(CPU)と GPU が同じ index で読む。<see cref="None"/> = 層指定なし(native Count)。</summary>
    public enum PlacementWorldDataLayer : byte
    {
        Height = 0,         // u16(offset/scale で m へ)
        Slope = 1,          // u8(deg/90)
        Curvature = 2,      // u8(128 中心)
        MaterialId = 3,     // u8
        Flow = 4,           // u8
        Occlusion = 5,      // u8
        DistanceWater = 6,  // u8
        DistanceRoad = 7,   // u8
        DistanceObject = 8, // u8
        Occupancy = 9,      // u8(0/255)
        Paint0 = 10,
        Paint1 = 11,
        Paint2 = 12,
        Paint3 = 13,
        BiomeId = 14,       // u8
        BiomeWeight = 15,   // u8
        Relief = 16,        // u8(128 中心 = 周りの平均と同じ高さ)
        SunExposure = 17,   // u8(日当たり 0..1)
        None = 18,          // native Count(既定値なので保存されない = 番号を動かしても既存アセットに影響しない)
    }

    /// <summary>viability 式(§5.3)の命令。レジスタ機械(Fixed × 16)。</summary>
    public enum PlacementOpCode : byte
    {
        Const = 0,          // dst = p0
        WorldData = 1,      // dst = 層 layer の双一次値(0..1。Height は m)
        Range = 2,          // dst = a が [p0, p1] なら 1、外側は p2 幅の smoothstep で 0 へ
        Curve = 3,          // dst = 区分線形(curvePoints[p0 .. p0+p1) = (x,y) 対)(a)
        Noise = 4,          // dst = 値ノイズ(x × p0, z × p0, seed + p1)
        ParentDistance = 5, // dst = 親からの距離(m。根は 0)
        BiomeWeight = 6,    // dst = バイオーム重み(0..1)
        Mul = 7,            // dst = a × b
        Add = 8,            // dst = a + b
        Max = 9,
        Min = 10,
        Lerp = 11,          // dst = lerp(a, b, c)
        Remap = 12,         // dst = remap(a: [p0,p1] → [p2,p3])
        Invert = 13,        // dst = 1 − a
        Smoothstep = 14,    // dst = smoothstep((a − p0) / (p1 − p0))
        Threshold = 15,     // dst = a ≥ p0 ? 1 : 0
        Output = 16,        // 出力 = saturate(a)
    }

    /// <summary>1 命令(native PlacementInstr。p0..p3 は Q16.16 か整数 index)。</summary>
    public record struct PlacementInstruction(
        PlacementOpCode Op, byte Dst = 0, byte A = 0, byte B = 0, byte C = 0, byte Layer = 0,
        int P0 = 0, int P1 = 0, int P2 = 0, int P3 = 0);

    /// <summary>命令列 + 曲線点(x, y 対の平坦列)。</summary>
    public sealed class PlacementProgram
    {
        public const int RegisterCount = 16;
        public const int MaxCurvePoints = 64;

        public List<PlacementInstruction> Instructions { get; } = new();
        public List<int> CurvePoints { get; } = new();
    }
}
