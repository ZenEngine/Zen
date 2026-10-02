// 地形 WorldData サンプラの検証/デバッグ用プローブ(ProceduralLandscape.md §4 L0)。
// 1 スレッド = 1 プローブ点 {x, z, lod, slot}。ZnShaders.Terrain.WorldData の同じ関数で値を引き
// {value, ok} を書く。RendererTests TerrainWorldDataGpuTest が CPU 参照(同じ双一次)と突き合わせる。
import ZnShaders.Terrain.WorldData;

struct TerrainWorldDataProbeConstants
{
    uint probeSrv;      // ByteAddressBuffer: float4 {x, z, lod, slot} × probeCount
    uint resultUav;     // RWByteAddressBuffer: float2 {value, ok} × probeCount
    uint probeCount;
    uint _pad0;

    // ---- TerrainWorldDataParams(平坦)----
    uint worldDataTableSrv;
    uint worldDataSectorsX;
    uint worldDataSectorsZ;
    uint worldDataLodCount;

    float worldDataOriginX;
    float worldDataOriginZ;
    float worldDataSectorSize;
    float worldDataSpacing;

    float worldDataHeightOffset;
    float worldDataHeightScale;
    uint worldDataNodeCount;
    uint _pad1;
};
ConstantBuffer<TerrainWorldDataProbeConstants> gProbe : register(b2);

// 層番号ではない予約値(層は 0〜31 程度。既存の 16 / 17 = Relief / SunExposure と衝突させない)。この値と完全一致なら
// SampleTerrainWorldDataHeightNormal の法線成分を返す(X / Z)。
static const uint kProbeSlotNormalX = 1000u;
static const uint kProbeSlotNormalZ = 1001u;

TerrainWorldDataParams ProbeWorldData()
{
    TerrainWorldDataParams p;
    p.tableSrv = gProbe.worldDataTableSrv;
    p.sectorsX = gProbe.worldDataSectorsX;
    p.sectorsZ = gProbe.worldDataSectorsZ;
    p.lodCount = gProbe.worldDataLodCount;
    p.originX = gProbe.worldDataOriginX;
    p.originZ = gProbe.worldDataOriginZ;
    p.sectorSizeMeters = gProbe.worldDataSectorSize;
    p.sampleSpacing = gProbe.worldDataSpacing;
    p.heightOffset = gProbe.worldDataHeightOffset;
    p.heightScale = gProbe.worldDataHeightScale;
    p.nodeCount = gProbe.worldDataNodeCount;
    p._pad = 0;
    return p;
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsTerrainWorldDataProbe(uint3 dtid : SV_DispatchThreadID)
{
    const uint i = dtid.x;
    if (i >= gProbe.probeCount)
    {
        return;
    }
    ByteAddressBuffer probes = (DescriptorHandle<ByteAddressBuffer>)gProbe.probeSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gProbe.resultUav;
    const float4 probe = asfloat(probes.Load4(i * 16u));
    const uint lod = uint(probe.z + 0.5);
    const uint slot = uint(probe.w + 0.5);
    float value = 0.0;
    bool ok = false;
    if (slot == kProbeSlotNormalX || slot == kProbeSlotNormalZ)
    {
        // 高さ + 法線(中央差分)。地形の縁で隣が読めないときの代用の検証。
        float height;
        float3 normal;
        ok = SampleTerrainWorldDataHeightNormal(ProbeWorldData(), probe.xy, lod, height, normal);
        value = slot == kProbeSlotNormalX ? normal.x : normal.z;
    }
    else
    {
        ok = SampleTerrainWorldDataUnorm(ProbeWorldData(), slot, probe.xy, lod, value);
    }
    results.Store2(i * 8u, uint2(asuint(value), ok ? 1u : 0u));
}
