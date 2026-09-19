// **配置 viability 式の GPU バックエンド**(Docs/Design/ProceduralLandscape.md §5.3)。
// CPU 決定実装(ZnPlacementCook/PlacementViability.cpp)と同じ命令列を、同じ Q16.16 固定小数(int32・int64 中間)で評価する。
// 仕様は「一致は要求しない(許容差)」だが、整数演算だけで閉じるので実際には CPU とビット一致する(RendererTests
// PlacementViabilityGpuTest が固定)。既知の差分は本ファイル末尾の「CPU との差」を参照。
//
// WorldData 読み: CPU は地形全体の 1 枚のテクセル格子(PlacementWorldDataView)を読むが、GPU はノード別 257² テクスチャ
// (境界サンプル共有)を読む。ここでは「全体テクセル座標 → ノード + ノード内座標」を整数で写して同じ 4 テクセルを取り出す
// (LOD0 固定 = 配置の論理 mip)。
module "ZnShaders.Placement.Viability";

import ZnShaders.Terrain.WorldData;

// ---- 固定小数(Q16.16)。ZnPlacementCook/FixedPoint.h と 1:1 ----
public static const int kPlacementFixedShift = 16;
public static const int kPlacementFixedOne = 1 << 16;
public static const int kPlacementFixedHalf = 1 << 15;
public static const int kPlacementFixedMax = 0x7FFFFFFF;
public static const int kPlacementFixedMin = int(0x80000000u);

public int PlacementFixedMul(int a, int b)
{
    return int((int64_t(a) * int64_t(b)) >> kPlacementFixedShift);
}

public int PlacementFixedDiv(int a, int b)
{
    if (b == 0)
    {
        return a < 0 ? kPlacementFixedMin : kPlacementFixedMax;
    }
    const int64_t q = (int64_t(a) << kPlacementFixedShift) / int64_t(b);
    return q > int64_t(kPlacementFixedMax) ? kPlacementFixedMax : (q < int64_t(kPlacementFixedMin) ? kPlacementFixedMin : int(q));
}

public int PlacementFixedClamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
public int PlacementFixedSaturate(int v) { return PlacementFixedClamp(v, 0, kPlacementFixedOne); }
public int PlacementFixedLerp(int a, int b, int t) { return a + PlacementFixedMul(b - a, t); }
public int PlacementFixedFloor(int v) { return v >> kPlacementFixedShift; }
public int PlacementFixedFrac(int v) { return v & (kPlacementFixedOne - 1); }

public int PlacementFixedSmoothstep(int t)
{
    const int s = PlacementFixedSaturate(t);
    const int s2 = PlacementFixedMul(s, s);
    return PlacementFixedMul(s2, (3 << kPlacementFixedShift) - 2 * s);
}

public int PlacementFixedInverseLerp(int v, int lo, int hi)
{
    if (hi == lo)
    {
        return v >= hi ? kPlacementFixedOne : 0;
    }
    return PlacementFixedSaturate(PlacementFixedDiv(v - lo, hi - lo));
}

/** 0..1 → u16(+0.5 切り捨て)。 */
public uint PlacementFixedToU16Norm(int v)
{
    const int s = PlacementFixedSaturate(v);
    return uint((int64_t(s) * 65535 + kPlacementFixedHalf) >> kPlacementFixedShift);
}

// ---- 整数ハッシュ(ZnPlacementCook/PlacementHash.h と 1:1)----
public uint64_t PlacementMix64(uint64_t v)
{
    v += 0x9E3779B97F4A7C15ull;
    v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ull;
    v = (v ^ (v >> 27)) * 0x94D049BB133111EBull;
    return v ^ (v >> 31);
}

public uint64_t PlacementHashCombine(uint64_t seed, uint64_t v)
{
    return PlacementMix64(seed ^ (v + 0x9E3779B97F4A7C15ull + (seed << 6) + (seed >> 2)));
}

int PlacementNoiseLattice(uint seed, int gx, int gz)
{
    uint64_t h = PlacementHashCombine(uint64_t(seed), uint64_t(uint(gx)));
    h = PlacementHashCombine(h, uint64_t(uint(gz)));
    return int((h >> 48) & 0xFFFFull);
}

/** 値ノイズ(格子ハッシュ + smoothstep 双一次)。x, z = 格子単位 Q16.16。0..1。 */
public int PlacementValueNoise(int x, int z, uint seed)
{
    const int ix = PlacementFixedFloor(x), iz = PlacementFixedFloor(z);
    const int fx = PlacementFixedSmoothstep(PlacementFixedFrac(x));
    const int fz = PlacementFixedSmoothstep(PlacementFixedFrac(z));
    const int n00 = PlacementNoiseLattice(seed, ix, iz), n10 = PlacementNoiseLattice(seed, ix + 1, iz);
    const int n01 = PlacementNoiseLattice(seed, ix, iz + 1), n11 = PlacementNoiseLattice(seed, ix + 1, iz + 1);
    return PlacementFixedLerp(PlacementFixedLerp(n00, n10, fx), PlacementFixedLerp(n01, n11, fx), fz);
}

// ---- 命令列(ZnRenderer/PlacementViabilityGpu.h PlacementInstrGpu と 1:1 = 24B)----
public static const uint kPlacementInstrGpuStride = 24;
public static const uint kPlacementRegisterCount = 16;
public static const uint kPlacementMaxCurvePoints = 64;

public static const uint kPlacementOpConst = 0;
public static const uint kPlacementOpWorldData = 1;
public static const uint kPlacementOpRange = 2;
public static const uint kPlacementOpCurve = 3;
public static const uint kPlacementOpNoise = 4;
public static const uint kPlacementOpParentDistance = 5;
public static const uint kPlacementOpBiomeWeight = 6;
public static const uint kPlacementOpMul = 7;
public static const uint kPlacementOpAdd = 8;
public static const uint kPlacementOpMax = 9;
public static const uint kPlacementOpMin = 10;
public static const uint kPlacementOpLerp = 11;
public static const uint kPlacementOpRemap = 12;
public static const uint kPlacementOpInvert = 13;
public static const uint kPlacementOpSmoothstep = 14;
public static const uint kPlacementOpThreshold = 15;
public static const uint kPlacementOpOutput = 16;

/** opDstAB = op | dst<<8 | a<<16 | b<<24、cLayer = c | layer<<8。p0..p3 = Q16.16。 */
public struct PlacementInstrGpu
{
    public uint opDstAB;
    public uint cLayer;
    public int p0;
    public int p1;
    public int p2;
    public int p3;
};

public PlacementInstrGpu LoadPlacementInstr(ByteAddressBuffer instrs, uint index)
{
    const uint base = index * kPlacementInstrGpuStride;
    const uint4 w0 = instrs.Load4(base);
    const uint2 w1 = instrs.Load2(base + 16u);
    PlacementInstrGpu i;
    i.opDstAB = w0.x;
    i.cLayer = w0.y;
    i.p0 = int(w0.z);
    i.p1 = int(w0.w);
    i.p2 = int(w1.x);
    i.p3 = int(w1.y);
    return i;
}

// ---- WorldData 層 → TerrainWorldDataRowGpu の列 ----
public static const uint kPlacementWorldDataLayerCount = 16;
public static const uint kPlacementWorldDataSlotNone = 0xFFFFFFFFu;

/**
* PlacementWorldDataLayer(PlacementTypes.h §4.1 の並び)→ 行スロット。ここが唯一の対応表。
* TODO(ProceduralLandscape.md §4.1): Flow / Occlusion / Distance* / Occupancy / Paint0..3 / BiomeId / BiomeWeight は
* ランタイム(TerrainWorldDataRowGpu)がまだ持たない = 層なし(0)。行を拡張したらここに列を足す。
*/
public uint PlacementWorldDataLayerToSlot(uint layer)
{
    switch (layer)
    {
    case 0: return kTerrainWorldDataSlotHeight;     // Height(u16)
    case 1: return kTerrainWorldDataSlotSlope;      // Slope(u8)
    case 2: return kTerrainWorldDataSlotCurvature;  // Curvature(u8)
    case 3: return kTerrainWorldDataSlotMaterialId; // MaterialId(u8)
    default: return kPlacementWorldDataSlotNone;
    }
}

/** 評価入力(PlacementViabilityContext と 1:1。座標は地形原点基準 m の Q16.16)。 */
public struct PlacementViabilityInputs
{
    public TerrainWorldDataParams worldData;
    public int x;
    public int z;
    public int parentDistance;
    public int biomeWeight;
    public uint noiseSeed;
    /** Height u16 → m: offset + value × scale(cook が量子化した Q16.16。worldData の float は使わない = CPU と同値)。 */
    public int heightOffsetFixed;
    public int heightScaleFixed;
};

/**
* 全体テクセル格子 (tx, tz)(clamp 済み)の生整数値を LOD0 ノードから読む。
* ノード = tx / 256(右端は最後のノードの共有境界サンプル)。UNORM を float で読み最大値で戻す(u8/u16 は正確に復元できる)。
*/
uint PlacementLoadGlobalTexel(TerrainWorldDataParams p, uint slot, uint tx, uint tz, uint maxValue)
{
    const uint gx = min(tx / kTerrainWorldDataQuadsPerNode, p.sectorsX - 1u);
    const uint gz = min(tz / kTerrainWorldDataQuadsPerNode, p.sectorsZ - 1u);
    const uint node = TerrainWorldDataNodeIndex(p, 0u, gx, gz);
    const uint srv = TerrainWorldDataSrv(p, node, slot);
    if (srv == kTerrainWorldDataInvalidSrv)
    {
        return 0u;
    }
    Texture2D<float> tex = (DescriptorHandle<Texture2D<float>>)srv;
    const uint i = tx - gx * kTerrainWorldDataQuadsPerNode;
    const uint j = tz - gz * kTerrainWorldDataQuadsPerNode;
    const float v = tex.Load(int3(int(i), int(j), 0));
    return uint(v * float(maxValue) + 0.5);
}

/**
* PlacementGeometry.cpp PlacementSampleWorldData と同じ固定小数双一次。
* texel = m / texelMeters(FixedDiv)、floor/frac、上段→下段の lerp 順、正規化 raw<<16/max、Height = offset + value × scale。
* 層なし(スロット無し・SRV 無し)は false。座標は CPU 同様 clamp(範囲外でも false にしない)。
*/
public bool SamplePlacementWorldDataFixed(PlacementViabilityInputs inputs, uint layer, out int outValue)
{
    outValue = 0;
    const uint slot = PlacementWorldDataLayerToSlot(layer);
    const TerrainWorldDataParams p = inputs.worldData;
    if (slot == kPlacementWorldDataSlotNone || p.tableSrv == kTerrainWorldDataInvalidSrv || p.nodeCount == 0u || p.sectorsX == 0u || p.sectorsZ == 0u)
    {
        return false;
    }
    // 層の有無は (0,0) ノードの行で決める(cook は全ノード同じ層集合を持つ)。
    if (TerrainWorldDataSrv(p, TerrainWorldDataNodeIndex(p, 0u, 0u, 0u), slot) == kTerrainWorldDataInvalidSrv)
    {
        return false;
    }
    // texelsPerSector = 256(0.5 m 層。セクタ = 128 m)→ texelMeters = FixedDiv(128, 256)。
    const int texelM = PlacementFixedDiv(128 << kPlacementFixedShift, int(kTerrainWorldDataQuadsPerNode) << kPlacementFixedShift);
    const int fx = PlacementFixedDiv(inputs.x, texelM), fz = PlacementFixedDiv(inputs.z, texelM);
    const int ix = PlacementFixedFloor(fx), iz = PlacementFixedFloor(fz);
    const int tx = PlacementFixedFrac(fx), tz = PlacementFixedFrac(fz);
    const int width = int(p.sectorsX * kTerrainWorldDataQuadsPerNode + 1u);
    const int height = int(p.sectorsZ * kTerrainWorldDataQuadsPerNode + 1u);
    const uint maxValue = slot == kTerrainWorldDataSlotHeight ? 65535u : 255u;
    const uint x0 = uint(PlacementFixedClamp(ix, 0, width - 1)), x1 = uint(PlacementFixedClamp(ix + 1, 0, width - 1));
    const uint z0 = uint(PlacementFixedClamp(iz, 0, height - 1)), z1 = uint(PlacementFixedClamp(iz + 1, 0, height - 1));
    const uint v00 = PlacementLoadGlobalTexel(p, slot, x0, z0, maxValue);
    const uint v10 = PlacementLoadGlobalTexel(p, slot, x1, z0, maxValue);
    const uint v01 = PlacementLoadGlobalTexel(p, slot, x0, z1, maxValue);
    const uint v11 = PlacementLoadGlobalTexel(p, slot, x1, z1, maxValue);
    // 正規化 raw<<16/max(raw ≤ 65535 なので uint32 に収まる。CPU の int64 除算と同値)。
    const int n00 = int((v00 << kPlacementFixedShift) / maxValue);
    const int n10 = int((v10 << kPlacementFixedShift) / maxValue);
    const int n01 = int((v01 << kPlacementFixedShift) / maxValue);
    const int n11 = int((v11 << kPlacementFixedShift) / maxValue);
    const int top = PlacementFixedLerp(n00, n10, tx);
    const int bottom = PlacementFixedLerp(n01, n11, tx);
    int value = PlacementFixedLerp(top, bottom, tz);
    if (slot == kTerrainWorldDataSlotHeight)
    {
        value = inputs.heightOffsetFixed + PlacementFixedMul(value, inputs.heightScaleFixed);
    }
    outValue = value;
    return true;
}

int PlacementEvalCurve(ByteAddressBuffer curvePoints, uint pointCount, uint first, uint count, int x)
{
    if (count == 0u || count > kPlacementMaxCurvePoints || first + count * 2u > pointCount)
    {
        return 0;
    }
    if (x <= int(curvePoints.Load(first * 4u)))
    {
        return int(curvePoints.Load((first + 1u) * 4u));
    }
    const uint last = first + (count - 1u) * 2u;
    if (x >= int(curvePoints.Load(last * 4u)))
    {
        return int(curvePoints.Load((last + 1u) * 4u));
    }
    [loop]
    for (uint i = 1u; i < count; ++i)
    {
        const uint p = first + i * 2u;
        const int x1 = int(curvePoints.Load(p * 4u));
        if (x <= x1)
        {
            const int x0 = int(curvePoints.Load((p - 2u) * 4u));
            const int y0 = int(curvePoints.Load((p - 1u) * 4u));
            const int y1 = int(curvePoints.Load((p + 1u) * 4u));
            return PlacementFixedLerp(y0, y1, PlacementFixedInverseLerp(x, x0, x1));
        }
    }
    return int(curvePoints.Load((last + 1u) * 4u));
}

/**
* 命令列の評価(0..65535)。PlacementViability.cpp EvaluatePlacementViability と同じ規則:
* 命令列が空 = 65535、レジスタ範囲外/未知の op = 0、Output 無し = 0。
* instrs = PlacementInstrGpu[instrCount](raw SRV)、curvePoints = int[curvePointCount](raw SRV)。
*/
public uint EvaluatePlacementViability(ByteAddressBuffer instrs, uint instrCount, ByteAddressBuffer curvePoints, uint curvePointCount, PlacementViabilityInputs inputs)
{
    if (instrCount == 0u)
    {
        return 65535u;
    }
    int regs[16];
    [unroll]
    for (uint r = 0u; r < kPlacementRegisterCount; ++r)
    {
        regs[r] = 0;
    }
    int output = 0;
    bool produced = false;
    [loop]
    for (uint k = 0u; k < instrCount; ++k)
    {
        const PlacementInstrGpu instr = LoadPlacementInstr(instrs, k);
        const uint op = instr.opDstAB & 0xFFu;
        const uint dst = (instr.opDstAB >> 8) & 0xFFu;
        const uint ra = (instr.opDstAB >> 16) & 0xFFu;
        const uint rb = (instr.opDstAB >> 24) & 0xFFu;
        const uint rc = instr.cLayer & 0xFFu;
        const uint layer = (instr.cLayer >> 8) & 0xFFu;
        if (dst >= kPlacementRegisterCount || ra >= kPlacementRegisterCount || rb >= kPlacementRegisterCount || rc >= kPlacementRegisterCount)
        {
            return 0u;
        }
        const int a = regs[ra], b = regs[rb], c = regs[rc];
        int r = 0;
        switch (op)
        {
        case kPlacementOpConst: r = instr.p0; break;
        case kPlacementOpWorldData:
        {
            int v = 0;
            if (layer >= kPlacementWorldDataLayerCount || !SamplePlacementWorldDataFixed(inputs, layer, v))
            {
                v = 0;
            }
            r = v;
            break;
        }
        case kPlacementOpRange:
        {
            const int lo = instr.p0, hi = instr.p1, w = instr.p2;
            if (a >= lo && a <= hi)
            {
                r = kPlacementFixedOne;
            }
            else if (w <= 0)
            {
                r = 0;
            }
            else if (a < lo)
            {
                r = PlacementFixedSmoothstep(PlacementFixedInverseLerp(a, lo - w, lo));
            }
            else
            {
                r = PlacementFixedSmoothstep(PlacementFixedInverseLerp(a, hi + w, hi));
            }
            break;
        }
        case kPlacementOpCurve:
            r = PlacementEvalCurve(curvePoints, curvePointCount, uint(instr.p0), uint(instr.p1), a);
            break;
        case kPlacementOpNoise:
            r = PlacementValueNoise(PlacementFixedMul(inputs.x, instr.p0), PlacementFixedMul(inputs.z, instr.p0), inputs.noiseSeed + uint(instr.p1));
            break;
        case kPlacementOpParentDistance: r = inputs.parentDistance; break;
        case kPlacementOpBiomeWeight: r = inputs.biomeWeight; break;
        case kPlacementOpMul: r = PlacementFixedMul(a, b); break;
        case kPlacementOpAdd: r = a + b; break;
        case kPlacementOpMax: r = max(a, b); break;
        case kPlacementOpMin: r = min(a, b); break;
        case kPlacementOpLerp: r = PlacementFixedLerp(a, b, c); break;
        case kPlacementOpRemap: r = PlacementFixedLerp(instr.p2, instr.p3, PlacementFixedInverseLerp(a, instr.p0, instr.p1)); break;
        case kPlacementOpInvert: r = kPlacementFixedOne - a; break;
        case kPlacementOpSmoothstep: r = PlacementFixedSmoothstep(PlacementFixedInverseLerp(a, instr.p0, instr.p1)); break;
        case kPlacementOpThreshold: r = a >= instr.p0 ? kPlacementFixedOne : 0; break;
        case kPlacementOpOutput:
            output = PlacementFixedSaturate(a);
            produced = true;
            break;
        default:
            return 0u;
        }
        if (op != kPlacementOpOutput)
        {
            regs[dst] = r;
        }
    }
    return produced ? PlacementFixedToU16Norm(output) : 0u;
}

// ---- CPU との差 ----
// - 演算はすべて int32/int64 で CPU と同じ式・同じ順序 = ビット一致(PlacementViabilityGpuTest が厳密一致で固定)。
// - テクセルは UNORM テクスチャを float で読み `uint(v × max + 0.5)` で生整数へ戻す。UNORM→float は raw/max を最近接で
//   表現するため u8/u16 は正確に復元できる(誤差 < 0.5 LSB)。行が u16/u8 の typed SRV を持てば Load<uint> に置き換える。
// - 層の有無はノード (0,0) の行で決める(CPU は層 1 枚のポインタ)。
// - texelsPerSector は 256(0.5 m 層・セクタ 128 m)固定。CPU の PlacementWorldDataLayerView.texelsPerSector と同値であること。
