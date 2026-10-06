// 髪の密度ボリューム(Docs/Design/StrandHair.md §6.2)。エンジン専用。グルームごとに 1 つ(ローカル空間の境界箱。剛体なので 1 回だけ作る)。
// 升の値 = 升を通る毛の「長さ × 直径」の和 ÷ 升の体積 [1/m] = 減衰係数(どの向きから見ても、単位長さあたり期待される毛の横断本数)。
// 光へ向けて辿って積分すると、手前の毛の本数(光学的厚み)になる(ZnShaders/Shading/HairScatter.slang の HairDensityOpticalDepth)。
// 段:
//   1. CsHairDensityClear      : 集積(R32_UINT の固定小数点)を 0 に
//   2. CsHairDensityAccumulate : ストランド 1 本 = 1 スレッド。線分を升の大きさの半分の歩幅で辿り、通った升へ足す(InterlockedAdd)
//   3. CsHairDensityResolve    : 固定小数点 → R16F の 3D テクスチャ
import ZnShaders.Scene.HairGroom;

static const float kHairDensityFixedScale = 4096.0; // 1/m の固定小数点(1 = 4096)

struct HairDensityConstants
{
    float3 boundsMin;        // グルームの境界箱(ローカル)
    uint resolution;         // 升の数(一辺)
    float3 boundsMax;
    float maxRadius;         // 半径の量子化の基準(m)

    uint pointsSrv;          // raw: 量子化した点
    uint strandsSrv;         // raw: HairStrandGpu[]
    uint clustersSrv;        // raw: クラスタの境界箱
    uint strandCount;

    uint accumulateUav;      // RW raw: uint[resolution³]
    uint volumeUav;          // RWTexture3D<float>
    float widthScale;        // 幅の倍率
    float _pad0;
};
ConstantBuffer<HairDensityConstants> gHairDensity : register(b2);

uint VoxelIndex(uint3 voxel)
{
    return (voxel.z * gHairDensity.resolution + voxel.y) * gHairDensity.resolution + voxel.x;
}

[numthreads(256, 1, 1)]
[shader("compute")]
void CsHairDensityClear(uint3 id : SV_DispatchThreadID)
{
    const uint count = gHairDensity.resolution * gHairDensity.resolution * gHairDensity.resolution;
    if (id.x >= count)
    {
        return;
    }
    RWByteAddressBuffer accumulate = (DescriptorHandle<RWByteAddressBuffer>)gHairDensity.accumulateUav;
    accumulate.Store(id.x * 4, 0u);
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairDensityAccumulate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairDensity.strandCount)
    {
        return;
    }
    ByteAddressBuffer points = (DescriptorHandle<ByteAddressBuffer>)gHairDensity.pointsSrv;
    ByteAddressBuffer strands = (DescriptorHandle<ByteAddressBuffer>)gHairDensity.strandsSrv;
    ByteAddressBuffer clusters = (DescriptorHandle<ByteAddressBuffer>)gHairDensity.clustersSrv;
    RWByteAddressBuffer accumulate = (DescriptorHandle<RWByteAddressBuffer>)gHairDensity.accumulateUav;

    const HairStrandGpu strand = LoadHairStrand(strands, id.x);
    float3 boundsMin, boundsMax;
    LoadHairClusterBounds(clusters, HairStrandCluster(strand), boundsMin, boundsMax);
    const float3 extent = max(gHairDensity.boundsMax - gHairDensity.boundsMin, 1e-6);
    const float3 voxelSize = extent / float(gHairDensity.resolution);
    const float voxelVolume = voxelSize.x * voxelSize.y * voxelSize.z;
    const float stepLength = min(min(voxelSize.x, voxelSize.y), voxelSize.z) * 0.5;

    const uint pointCount = HairStrandPointCount(strand);
    float previousRadius;
    float3 previous = DecodeHairPoint(points, strand.pointOffset, boundsMin, boundsMax, gHairDensity.maxRadius, previousRadius);
    for (uint i = 1; i < pointCount; ++i)
    {
        float currentRadius;
        const float3 current = DecodeHairPoint(points, strand.pointOffset + i, boundsMin, boundsMax, gHairDensity.maxRadius, currentRadius);
        const float3 axis = current - previous;
        const float length = sqrt(dot(axis, axis));
        const float diameter = (previousRadius + currentRadius) * gHairDensity.widthScale;
        const uint steps = max(uint(ceil(length / stepLength)), 1u);
        const float sampleLength = length / float(steps);
        // 歩幅ごとの寄与 = 長さ × 直径 ÷ 升の体積(減衰係数の単位 1/m)。
        const uint fixed = uint(sampleLength * diameter / voxelVolume * kHairDensityFixedScale + 0.5);
        if (fixed == 0u)
        {
            previous = current;
            previousRadius = currentRadius;
            continue;
        }
        for (uint s = 0; s < steps; ++s)
        {
            const float3 p = lerp(previous, current, (float(s) + 0.5) / float(steps));
            const float3 relative = (p - gHairDensity.boundsMin) / extent;
            if (any(relative < 0.0) || any(relative >= 1.0))
            {
                continue;
            }
            const uint3 voxel = min(uint3(relative * float(gHairDensity.resolution)), gHairDensity.resolution - 1u);
            accumulate.InterlockedAdd(VoxelIndex(voxel) * 4, fixed);
        }
        previous = current;
        previousRadius = currentRadius;
    }
}

[numthreads(4, 4, 4)]
[shader("compute")]
void CsHairDensityResolve(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= gHairDensity.resolution))
    {
        return;
    }
    RWByteAddressBuffer accumulate = (DescriptorHandle<RWByteAddressBuffer>)gHairDensity.accumulateUav;
    RWTexture3D<float> volume = (DescriptorHandle<RWTexture3D<float>>)gHairDensity.volumeUav;
    volume[id] = float(accumulate.Load(VoxelIndex(id) * 4)) / kHairDensityFixedScale;
}
