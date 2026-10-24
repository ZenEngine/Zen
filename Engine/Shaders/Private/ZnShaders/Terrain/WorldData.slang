// **地形 WorldData の共通サンプラ**(Docs/Design/ProceduralLandscape.md §4.2)。
// 配置(散布 CS)・地表合成・ゲームプレイ系のデバッグ表示が、同じ関数で「ワールド XZ → ノード → テクセル」を引く。
// ノード index は TerrainProduct.h の採番規約(粗→細、LOD 内は z 優先)から算術で決める = 索引テーブル不要。
// 値は cook が量子化した整数(R16/R8 UNORM)をそのまま読む(配置の入力を浮動小数の中間値にしない)。
// C++ 側の対 = ZnRenderer/TerrainRenderResource.h TerrainWorldDataGpu / TerrainWorldDataRowGpu(48B / 72B = 18 スロット × SRV)。
// CPU 参照 = ZnEngine/Terrain/TerrainWorldData.h(同じ双一次・同じ境界規則)。
module "ZnShaders.Terrain.WorldData";

/** 参照一式(48B。C++ TerrainWorldDataGpu と 1:1)。 */
public struct TerrainWorldDataParams
{
    public uint tableSrv;          // TerrainWorldDataRowGpu[nodeCount](raw SRV)
    public uint sectorsX;
    public uint sectorsZ;
    public uint lodCount;
    public float originX;          // LOD0 セクタ (0,0) の (-x,-z) 角(ワールド。entity 平行移動込み)
    public float originZ;
    public float sectorSizeMeters; // = sampleSpacing × 256
    public float sampleSpacing;    // LOD0 のサンプル間隔
    public float heightOffset;     // h = heightOffset + unorm × heightScale(entity の y 平行移動込み)
    public float heightScale;
    public uint nodeCount;
    public uint _pad;
};

public static const uint kTerrainWorldDataRowStride = 72; // 18 スロット × 4B(C++ kTerrainWorldDataRowStride と同値)
public static const uint kTerrainWorldDataSlotCount = 18;
public static const uint kTerrainWorldDataSamplesPerNode = 257;
public static const uint kTerrainWorldDataQuadsPerNode = 256;
public static const uint kTerrainWorldDataInvalidSrv = 0xFFFFFFFFu;

/** 行内の層スロット(列)。 */
public static const uint kTerrainWorldDataSlotHeight = 0;     // R16_Unorm
public static const uint kTerrainWorldDataSlotSlope = 1;      // R8_Unorm(度 / 90)
public static const uint kTerrainWorldDataSlotCurvature = 2;  // R8_Unorm(128/255 中心・±127/255 = ±kTerrainCurvatureRange)
public static const uint kTerrainWorldDataSlotMaterialId = 3; // R8_Unorm(ID / 255)
// 以下は L6/L7 の層(ProceduralLandscape.md §4.1。無い層は SRV 無効 = Sample* が false を返す)。
// 並びは PlacementWorldDataLayer(PlacementCook)/ TerrainWorldDataSlot(Engine)と同値。
public static const uint kTerrainWorldDataSlotFlow = 4;           // R8_Unorm(log 累積流量)
public static const uint kTerrainWorldDataSlotOcclusion = 5;      // R8_Unorm(0..1)
public static const uint kTerrainWorldDataSlotDistanceWater = 6;  // R8_Unorm(Log 距離 / R)
public static const uint kTerrainWorldDataSlotDistanceRoad = 7;
public static const uint kTerrainWorldDataSlotDistanceObject = 8;
public static const uint kTerrainWorldDataSlotOccupancy = 9;      // R8_Unorm(0 / 1)
public static const uint kTerrainWorldDataSlotPaint0 = 10;
public static const uint kTerrainWorldDataSlotPaint1 = 11;
public static const uint kTerrainWorldDataSlotPaint2 = 12;
public static const uint kTerrainWorldDataSlotPaint3 = 13;
public static const uint kTerrainWorldDataSlotBiomeId = 14;       // R8_Unorm(ID / 255)
public static const uint kTerrainWorldDataSlotBiomeWeight = 15;
public static const uint kTerrainWorldDataSlotRelief = 16;        // R8_Unorm(128/255 中心・±127/255 = ±ReliefRange m)
public static const uint kTerrainWorldDataSlotSunExposure = 17;   // R8_Unorm(0..1)

public uint TerrainWorldDataGridWidth(TerrainWorldDataParams p, uint lod)
{
    return (p.sectorsX + (1u << lod) - 1u) >> lod;
}

public uint TerrainWorldDataGridHeight(TerrainWorldDataParams p, uint lod)
{
    return (p.sectorsZ + (1u << lod) - 1u) >> lod;
}

/** (lod, gx, gz) → ノード index。record は粗→細で並び、各 LOD 内は gz 優先(TerrainBuild.cpp と同値)。 */
public uint TerrainWorldDataNodeIndex(TerrainWorldDataParams p, uint lod, uint gx, uint gz)
{
    uint base = 0;
    for (uint l = p.lodCount; l > lod + 1u; --l)
    {
        base += TerrainWorldDataGridWidth(p, l - 1u) * TerrainWorldDataGridHeight(p, l - 1u);
    }
    return base + gz * TerrainWorldDataGridWidth(p, lod) + gx;
}

/**
* ワールド XZ を LOD 段 lod のノードとノード内テクセル座標([0, 256]。境界サンプルは隣と共有)へ写す。
* 地形範囲外は false。範囲内の右端/下端は最後のノードの境界サンプルに乗る。
*/
public bool TerrainWorldDataLocate(TerrainWorldDataParams p, float2 worldXZ, uint lod, out uint outNodeIndex, out float2 outTexel)
{
    outNodeIndex = 0xFFFFFFFFu;
    outTexel = float2(0.0, 0.0);
    if (p.lodCount == 0u || lod >= p.lodCount || p.sectorSizeMeters <= 0.0)
    {
        return false;
    }
    const float nodeSize = p.sectorSizeMeters * float(1u << lod);
    const float2 local = worldXZ - float2(p.originX, p.originZ);
    const float2 extent = float2(float(p.sectorsX), float(p.sectorsZ)) * p.sectorSizeMeters;
    if (any(local < 0.0) || any(local > extent))
    {
        return false;
    }
    const uint gridW = TerrainWorldDataGridWidth(p, lod);
    const uint gridH = TerrainWorldDataGridHeight(p, lod);
    uint gx = min(uint(local.x / nodeSize), gridW - 1u);
    uint gz = min(uint(local.y / nodeSize), gridH - 1u);
    // テクセル = ノード内オフセット / (spacing × 2^lod)。格子外の右端は clamp(sectors が 2^lod で割り切れない段)。
    const float texelSize = p.sampleSpacing * float(1u << lod);
    float2 texel = (local - float2(float(gx), float(gz)) * nodeSize) / texelSize;
    outTexel = clamp(texel, 0.0, float(kTerrainWorldDataQuadsPerNode));
    outNodeIndex = TerrainWorldDataNodeIndex(p, lod, gx, gz);
    return outNodeIndex < p.nodeCount;
}

public uint TerrainWorldDataSrv(TerrainWorldDataParams p, uint nodeIndex, uint slot)
{
    if (p.tableSrv == kTerrainWorldDataInvalidSrv || nodeIndex >= p.nodeCount || slot >= kTerrainWorldDataSlotCount)
    {
        return kTerrainWorldDataInvalidSrv;
    }
    ByteAddressBuffer table = (DescriptorHandle<ByteAddressBuffer>)p.tableSrv;
    return table.Load(nodeIndex * kTerrainWorldDataRowStride + slot * 4u);
}

/**
* ノード層の 1 テクセル。ノード層は層ごとの Texture2DArray(ノード = スライス)で、行テーブルの SRV は
* 「そのノードの 1 スライスだけを見るビュー」なので、ビュー内 slice 0 を Load する(C++ TerrainNodeRenderResource の注記)。
*/
public float TerrainWorldDataLoad(uint srv, int x, int z)
{
    // srv は位置ごとに選んだノードの行(TerrainWorldDataSrv)= スレッド間で一様でない(nonuniform 必須)。
    Texture2DArray<float> tex = nonuniform((DescriptorHandle<Texture2DArray<float>>)srv);
    return tex.Load(int4(x, z, 0, 0));
}

/** ノード内テクセル座標で UNORM 層を双一次補間(Load ベース = サンプラ不要・決定的な 4 点)。 */
public float TerrainWorldDataBilinear(uint srv, float2 texel)
{
    const uint i0 = min(uint(texel.x), kTerrainWorldDataQuadsPerNode - 1u);
    const uint j0 = min(uint(texel.y), kTerrainWorldDataQuadsPerNode - 1u);
    const float tx = saturate(texel.x - float(i0));
    const float tz = saturate(texel.y - float(j0));
    const float v00 = TerrainWorldDataLoad(srv, int(i0), int(j0));
    const float v10 = TerrainWorldDataLoad(srv, int(i0 + 1u), int(j0));
    const float v01 = TerrainWorldDataLoad(srv, int(i0), int(j0 + 1u));
    const float v11 = TerrainWorldDataLoad(srv, int(i0 + 1u), int(j0 + 1u));
    return lerp(lerp(v00, v10, tx), lerp(v01, v11, tx), tz);
}

/** 層スロットの UNORM 値(0..1)を world XZ で双一次サンプル。範囲外・層無し = false。 */
public bool SampleTerrainWorldDataUnorm(TerrainWorldDataParams p, uint slot, float2 worldXZ, uint lod, out float outValue)
{
    outValue = 0.0;
    uint node;
    float2 texel;
    if (!TerrainWorldDataLocate(p, worldXZ, lod, node, texel))
    {
        return false;
    }
    const uint srv = TerrainWorldDataSrv(p, node, slot);
    if (srv == kTerrainWorldDataInvalidSrv)
    {
        return false;
    }
    outValue = TerrainWorldDataBilinear(srv, texel);
    return true;
}

/** 高さ(m)。 */
public bool SampleTerrainWorldDataHeight(TerrainWorldDataParams p, float2 worldXZ, uint lod, out float outY)
{
    float v;
    outY = 0.0;
    if (!SampleTerrainWorldDataUnorm(p, kTerrainWorldDataSlotHeight, worldXZ, lod, v))
    {
        return false;
    }
    outY = p.heightOffset + v * p.heightScale;
    return true;
}

/** 高さ(m)。地形の外・層が無ければ fallback。 */
public float SampleTerrainWorldDataHeightOr(TerrainWorldDataParams p, float2 worldXZ, uint lod, float fallback)
{
    float y;
    return SampleTerrainWorldDataHeight(p, worldXZ, lod, y) ? y : fallback;
}

/** 傾斜(度)。層が無ければ false。 */
public bool SampleTerrainWorldDataSlopeDegrees(TerrainWorldDataParams p, float2 worldXZ, uint lod, out float outDegrees)
{
    float v;
    outDegrees = 0.0;
    if (!SampleTerrainWorldDataUnorm(p, kTerrainWorldDataSlotSlope, worldXZ, lod, v))
    {
        return false;
    }
    outDegrees = v * 90.0;
    return true;
}

/**
* 高さ + 法線(中央差分・段 lod のサンプル間隔。端は中心値で代用 = 散布 CS の従来規則と同じ)。
*/
public bool SampleTerrainWorldDataHeightNormal(TerrainWorldDataParams p, float2 worldXZ, uint lod, out float outY, out float3 outNormal)
{
    outNormal = float3(0.0, 1.0, 0.0);
    if (!SampleTerrainWorldDataHeight(p, worldXZ, lod, outY))
    {
        return false;
    }
    const float d = p.sampleSpacing * float(1u << lod);
    // 隣が地形の外なら中心の高さで代用する。SampleTerrainWorldDataHeight は失敗でも out に 0 を書くので、
    // 一時変数で受けて成功したときだけ使う(直接渡すと 0m との差で縁の法線が大きく倒れる)。
    const float hx0 = SampleTerrainWorldDataHeightOr(p, worldXZ + float2(-d, 0.0), lod, outY);
    const float hx1 = SampleTerrainWorldDataHeightOr(p, worldXZ + float2(d, 0.0), lod, outY);
    const float hz0 = SampleTerrainWorldDataHeightOr(p, worldXZ + float2(0.0, -d), lod, outY);
    const float hz1 = SampleTerrainWorldDataHeightOr(p, worldXZ + float2(0.0, d), lod, outY);
    const float nx = (hx0 - hx1) / (2.0 * d);
    const float nz = (hz0 - hz1) / (2.0 * d);
    const float ny = 1.0 / sqrt(nx * nx + 1.0 + nz * nz);
    outNormal = float3(nx * ny, ny, nz * ny);
    return true;
}
