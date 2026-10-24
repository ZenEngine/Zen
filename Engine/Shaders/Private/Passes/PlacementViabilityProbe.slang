// 配置 viability 式(GPU バックエンド)の検証用プローブ(ProceduralLandscape.md §5.3)。
// 1 スレッド = 1 プローブ点 {x, z, parentDistance, biomeWeight}(Q16.16・地形原点基準 m)。
// ZnShaders.Placement.Viability の同じ関数で命令列を評価し u16 を uint で書く。
// RendererTests PlacementViabilityGpuTest が CPU 決定実装(EvaluatePlacementViability)と突き合わせる。
import ZnShaders.Terrain.WorldData;
import ZnShaders.Placement.Viability;

struct PlacementViabilityProbeConstants
{
    uint probeSrv;      // ByteAddressBuffer: int4 {x, z, parentDistance, biomeWeight} × probeCount
    uint resultUav;     // RWByteAddressBuffer: uint × probeCount
    uint probeCount;
    uint noiseSeed;

    uint instrSrv;      // PlacementInstrGpu[instrCount](raw SRV)
    uint instrCount;
    uint curveSrv;      // int[curvePointCount](raw SRV)
    uint curvePointCount;

    int heightOffsetFixed;
    int heightScaleFixed;
    uint _pad0;
    uint _pad1;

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
    uint _pad2;
};
ConstantBuffer<PlacementViabilityProbeConstants> gProbe : register(b2);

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
void CsPlacementViabilityProbe(uint3 dtid : SV_DispatchThreadID)
{
    const uint i = dtid.x;
    if (i >= gProbe.probeCount)
    {
        return;
    }
    ByteAddressBuffer probes = (DescriptorHandle<ByteAddressBuffer>)gProbe.probeSrv;
    ByteAddressBuffer instrs = (DescriptorHandle<ByteAddressBuffer>)gProbe.instrSrv;
    ByteAddressBuffer curve = (DescriptorHandle<ByteAddressBuffer>)gProbe.curveSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gProbe.resultUav;
    const int4 probe = int4(probes.Load4(i * 16u));
    PlacementViabilityInputs inputs;
    inputs.worldData = ProbeWorldData();
    inputs.x = probe.x;
    inputs.z = probe.y;
    inputs.parentDistance = probe.z;
    inputs.biomeWeight = probe.w;
    inputs.noiseSeed = gProbe.noiseSeed;
    inputs.heightOffsetFixed = gProbe.heightOffsetFixed;
    inputs.heightScaleFixed = gProbe.heightScaleFixed;
    results.Store(i * 4u, EvaluatePlacementViability(instrs, gProbe.instrCount, curve, gProbe.curvePointCount, inputs));
}
