// Clustered Deferred のライト カリング(コンピュート)。
//   1. CsBuildClusters : 画面タイル×指数 Z スライスの froxel を view 空間 AABB として構築する。
//   2. CsCullLights    : 各 froxel に重なるポイントライトを集めて per-cluster のライトリストへ書く。
// シェーディングは DeferredLighting.slang(PsDeferredLighting)が useClusters=1 でこのリストを走査する。
// froxel は幾何依存でないので深度プリパスに依存しない(アクティブクラスタ限定はフェーズ2)。
import ZnShaders.Shading.DeferredCommon;

// パス定数(b2)。C++ は生成ミラー(ClusteredLighting.CsCullLights.g.h の gClusterBuildConstantsCB)を充填する。
// CsBuildClusters / CsCullLights で共有(SSAO 方式: 1 つの superset を各エントリが必要分だけ使う)。
struct ClusterBuildConstants
{
    uint gridX;
    uint gridY;
    uint gridZ;
    uint tileSizePx;

    uint screenWidth;
    uint screenHeight;
    uint pointLightCount;
    uint maxLightsPerCluster;

    uint pointLightBufferIndex;   // GpuPointLight 配列 SRV
    uint clusterAabbIndex;        // build:UAV / cull:SRV(RWByteAddressBuffer / ByteAddressBuffer、各 32B)
    uint clusterLightCountIndex;  // cull:UAV(uint/cluster)
    uint clusterLightIndicesIndex;// cull:UAV(uint、cluster*maxLightsPerCluster ストライド。bit31=スポット)

    uint spotLightBufferIndex;    // GpuSpotLight 配列 SRV(64B)
    uint spotLightCount;
    float zNear;                  // クラスタ近距離(= camera near)
    float zFar;                   // クラスタ遠距離(reverse-Z 無限遠のため CVar 指定の有限値)

    // ローカル反射プローブ(GpuReflectionProbe 96B 配列)のクラスタ割り当て。プローブ 0 個なら書かない。
    uint reflectionProbeBufferIndex;
    uint reflectionProbeCount;
    uint clusterProbeCountIndex;   // cull:UAV(uint/cluster)
    uint clusterProbeIndicesIndex; // cull:UAV(uint、cluster*maxProbesPerCluster ストライド)

    uint maxProbesPerCluster;
    uint _clusterPad0;
    uint _clusterPad1;
    uint _clusterPad2;

    float4x4 invProj;             // clip→view(build: タイル隅を view 空間へ逆投影)
    float4x4 worldToView;         // world→view(cull: ライト位置を view 空間へ)
};
ConstantBuffer<ClusterBuildConstants> gCluster : register(b2);

// reverse-Z: depth=1 = 近平面(有限 w)。原点(カメラ)からのレイ方向として view 空間へ逆投影する。
float3 ScreenNdcToViewDir(float2 ndc)
{
    const float4 v = mul(gCluster.invProj, float4(ndc, 1.0, 1.0));
    return v.xyz / v.w;
}

// 原点からのレイ dir と平面 z=zPlane の交点(RH view 空間、カメラは -Z を向く → zPlane は負)。
float3 LineIntersectZPlane(float3 dir, float zPlane)
{
    return dir * (zPlane / dir.z);
}

bool SphereAabbIntersect(float3 c, float r, float3 mn, float3 mx)
{
    const float3 d = max(max(mn - c, float3(0.0, 0.0, 0.0)), c - mx);
    return dot(d, d) <= r * r;
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsBuildClusters(uint3 dtid : SV_DispatchThreadID)
{
    const uint clusterCount = gCluster.gridX * gCluster.gridY * gCluster.gridZ;
    const uint idx = dtid.x;
    if (idx >= clusterCount)
    {
        return;
    }

    const uint tileX = idx % gCluster.gridX;
    const uint tileY = (idx / gCluster.gridX) % gCluster.gridY;
    const uint slice = idx / (gCluster.gridX * gCluster.gridY);

    // タイルのスクリーン→NDC 範囲(スクリーン y は下向き → NDC は反転)。端タイルは画面内へクランプ。
    const float2 screen = float2(float(gCluster.screenWidth), float(gCluster.screenHeight));
    const float xMinPx = float(tileX * gCluster.tileSizePx);
    const float xMaxPx = min(float((tileX + 1) * gCluster.tileSizePx), screen.x);
    const float yMinPx = float(tileY * gCluster.tileSizePx);
    const float yMaxPx = min(float((tileY + 1) * gCluster.tileSizePx), screen.y);

    const float ndcXMin = xMinPx / screen.x * 2.0 - 1.0;
    const float ndcXMax = xMaxPx / screen.x * 2.0 - 1.0;
    const float ndcYTop = 1.0 - yMinPx / screen.y * 2.0;
    const float ndcYBot = 1.0 - yMaxPx / screen.y * 2.0;

    const float3 d0 = ScreenNdcToViewDir(float2(ndcXMin, ndcYTop));
    const float3 d1 = ScreenNdcToViewDir(float2(ndcXMax, ndcYTop));
    const float3 d2 = ScreenNdcToViewDir(float2(ndcXMin, ndcYBot));
    const float3 d3 = ScreenNdcToViewDir(float2(ndcXMax, ndcYBot));

    // 指数 Z スライスの前後平面(view 空間、負 Z)。
    const float ratio = gCluster.zFar / gCluster.zNear;
    const float sliceNear = gCluster.zNear * pow(ratio, float(slice) / float(gCluster.gridZ));
    const float sliceFar = gCluster.zNear * pow(ratio, float(slice + 1) / float(gCluster.gridZ));
    const float zN = -sliceNear;
    const float zF = -sliceFar;

    float3 p[8];
    p[0] = LineIntersectZPlane(d0, zN);
    p[1] = LineIntersectZPlane(d1, zN);
    p[2] = LineIntersectZPlane(d2, zN);
    p[3] = LineIntersectZPlane(d3, zN);
    p[4] = LineIntersectZPlane(d0, zF);
    p[5] = LineIntersectZPlane(d1, zF);
    p[6] = LineIntersectZPlane(d2, zF);
    p[7] = LineIntersectZPlane(d3, zF);

    float3 mn = p[0];
    float3 mx = p[0];
    [unroll]
    for (uint i = 1; i < 8; ++i)
    {
        mn = min(mn, p[i]);
        mx = max(mx, p[i]);
    }

    DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)gCluster.clusterAabbIndex;
    RWByteAddressBuffer aabb = handle;
    const uint base = idx * 32;
    aabb.Store3(base, asuint(mn));
    aabb.Store3(base + 16, asuint(mx));
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsCullLights(uint3 dtid : SV_DispatchThreadID)
{
    const uint clusterCount = gCluster.gridX * gCluster.gridY * gCluster.gridZ;
    const uint idx = dtid.x;
    if (idx >= clusterCount)
    {
        return;
    }

    DescriptorHandle<ByteAddressBuffer> aabbHandle = (DescriptorHandle<ByteAddressBuffer>)gCluster.clusterAabbIndex;
    ByteAddressBuffer aabb = aabbHandle;
    const uint abase = idx * 32;
    const float3 mn = asfloat(aabb.Load3(abase));
    const float3 mx = asfloat(aabb.Load3(abase + 16));

    DescriptorHandle<RWByteAddressBuffer> idxHandle = (DescriptorHandle<RWByteAddressBuffer>)gCluster.clusterLightIndicesIndex;
    RWByteAddressBuffer indices = idxHandle;
    DescriptorHandle<RWByteAddressBuffer> cntHandle = (DescriptorHandle<RWByteAddressBuffer>)gCluster.clusterLightCountIndex;
    RWByteAddressBuffer counts = cntHandle;

    const uint listBase = idx * gCluster.maxLightsPerCluster;
    uint count = 0;

    // ポイントライト(インデックスはそのまま)。
    for (uint li = 0; li < gCluster.pointLightCount && count < gCluster.maxLightsPerCluster; ++li)
    {
        const GpuPointLight light = LoadPointLight(gCluster.pointLightBufferIndex, li);
        const float3 centerView = mul(gCluster.worldToView, float4(light.position, 1.0)).xyz;
        if (SphereAabbIntersect(centerView, light.radius, mn, mx))
        {
            indices.Store((listBase + count) * 4, li);
            count += 1;
        }
    }

    // スポットライト(境界球 = position+radius で保守的にカリング)。bit31 を立てて種別を区別する。
    for (uint si = 0; si < gCluster.spotLightCount && count < gCluster.maxLightsPerCluster; ++si)
    {
        const GpuSpotLight light = LoadSpotLight(gCluster.spotLightBufferIndex, si);
        const float3 centerView = mul(gCluster.worldToView, float4(light.position, 1.0)).xyz;
        if (SphereAabbIntersect(centerView, light.radius, mn, mx))
        {
            indices.Store((listBase + count) * 4, si | 0x80000000u);
            count += 1;
        }
    }

    counts.Store(idx * 4, count);

    // ---- ローカル反射プローブ(境界球で保守的にカリング。Box は halfExtents の長さ)。 ----
    // **配列順(= CPU がサイズ降順に詰めた順)を保存して append する**: ライティングのペインターズ合成
    // (後勝ち=小プローブ優先)がクラスタリスト経由でも成立する要。
    if (gCluster.reflectionProbeCount > 0)
    {
        DescriptorHandle<ByteAddressBuffer> probeHandle = (DescriptorHandle<ByteAddressBuffer>)gCluster.reflectionProbeBufferIndex;
        ByteAddressBuffer probes = probeHandle;
        DescriptorHandle<RWByteAddressBuffer> pcntHandle = (DescriptorHandle<RWByteAddressBuffer>)gCluster.clusterProbeCountIndex;
        RWByteAddressBuffer probeCounts = pcntHandle;
        DescriptorHandle<RWByteAddressBuffer> pidxHandle = (DescriptorHandle<RWByteAddressBuffer>)gCluster.clusterProbeIndicesIndex;
        RWByteAddressBuffer probeIndices = pidxHandle;

        const uint probeListBase = idx * gCluster.maxProbesPerCluster;
        uint probeCount = 0;
        for (uint pi = 0; pi < gCluster.reflectionProbeCount && probeCount < gCluster.maxProbesPerCluster; ++pi)
        {
            const uint base = pi * 96; // GpuReflectionProbe(96B)
            const float3 position = asfloat(probes.Load3(base + 0));
            const uint shape = probes.Load(base + 28) & 0xFF;
            float boundingRadius;
            if (shape == 0)
            {
                boundingRadius = asfloat(probes.Load(base + 44)); // influenceRadius
            }
            else
            {
                const float3 halfExtents = asfloat(probes.Load3(base + 16));
                boundingRadius = length(halfExtents);
            }
            const float3 centerView = mul(gCluster.worldToView, float4(position, 1.0)).xyz;
            if (SphereAabbIntersect(centerView, boundingRadius, mn, mx))
            {
                probeIndices.Store((probeListBase + probeCount) * 4, pi);
                probeCount += 1;
            }
        }
        probeCounts.Store(idx * 4, probeCount);
    }
}
