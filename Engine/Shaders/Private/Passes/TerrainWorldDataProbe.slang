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
    const bool ok = SampleTerrainWorldDataUnorm(ProbeWorldData(), slot, probe.xy, lod, value);
    results.Store2(i * 8u, uint2(asuint(value), ok ? 1u : 0u));
}
