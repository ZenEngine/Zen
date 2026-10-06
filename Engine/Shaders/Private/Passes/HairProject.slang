// 髪(ストランド)の投影: グルームの点を画面へ投影して、ラスタの入力(HairScreenSegment)を作る
// (Docs/Design/StrandHair.md §4。ラスタの方式に依らない段)。エンジン専用。
//
// 1 スレッド = 1 ストランド。ストランドの点(頂点 LOD ごとの点バッファの連続した範囲。根 → 先)を順に復号・投影し、
// 隣り合う 2 点から線分を 1 本ずつ書く。書く位置はストランドごとに決まっている(segmentOffset)= 並行する書き込みが重ならない。
// 視点より手前(near より近い)の点を含む線分は長さ 0 で書く(ラスタが捨てる。件数は変えない)。
import ZnShaders.Core.Math;

// 量子化した点(8B。C++ の HairPackedPoint = GroomProductPoint と同じ並び)。
//   +0: x(16) | y(16) << 16   +4: z(16) | radius(8) << 16 | u(8) << 24
static const uint kHairPointStride = 8;

// ストランド(16B。C++ の HairStrandGpu と同じ並び)。
struct HairStrandGpu
{
    uint pointOffset;    // 点バッファの中の先頭(この頂点 LOD)
    uint segmentOffset;  // 線分バッファの中の先頭(= それより前のストランドの線分の数の和)
    uint packed;         // bit0..7 = 点の数(2 以上)/ bit8..23 = クラスタ番号
    float random;        // ストランド乱数 [0, 1)
};
static const uint kHairStrandStride = 16;
static const uint kHairClusterStride = 24; // クラスタの境界箱(float3 min, float3 max)

// 画面へ投影した線分(32B。HairRaster.slang の HairScreenSegment と同じ並び)。
struct HairScreenSegment
{
    float2 p0;
    float2 p1;
    float z0;
    float z1;
    float width;
    uint packed;     // bit0..21 = 根側の点の番号 / bit22 = 根の線分 / bit23 = 先の線分 / bit24..31 = ストランド乱数(8bit)
};
static const uint kHairSegmentStride = 32;

struct HairProjectConstants
{
    float4x4 localToWorld;   // グルームの空間 → ワールド
    float4x4 worldToClip;    // ワールド → クリップ(透視。w = 視点距離)

    uint pointsSrv;          // raw: 量子化した点
    uint strandsSrv;         // raw: HairStrandGpu[]
    uint clustersSrv;        // raw: クラスタの境界箱
    uint segmentsUav;        // RW raw: HairScreenSegment[]

    uint strandCount;
    float width;             // 画面の大きさ(画素)
    float height;
    float nearDistance;      // これより近い点を含む線分は捨てる

    float maxRadius;         // 半径の量子化の基準(m)
    float widthScale;        // 幅の倍率(GroomComponent)
    float pixelsPerUnitAtOne; // 視点距離 1 での「ワールド 1 単位 = 何画素」(= 射影の縦の倍率 × 高さ / 2)
    float lodKeep;           // 本数 LOD: ストランド乱数 ≥ lodKeep のストランドは描かない(全線分を長さ 0 で書く)。1 = 全部描く
};
ConstantBuffer<HairProjectConstants> gHairProject : register(b2);

struct ProjectedPoint
{
    float2 pixel;   // 画素座標(画素中心 = 整数 + 0.5)
    float distance; // 視点距離
    float radiusWs; // 半径(ワールド)
    bool valid;     // near より遠い
};

ProjectedPoint ProjectPoint(uint pointIndex, float3 boundsMin, float3 boundsMax)
{
    ByteAddressBuffer points = (DescriptorHandle<ByteAddressBuffer>)gHairProject.pointsSrv;
    const uint2 words = points.Load2(pointIndex * kHairPointStride);
    const float3 quantized = float3(float(words.x & 0xFFFFu), float(words.x >> 16), float(words.y & 0xFFFFu)) / 65535.0;
    const float3 local = lerp(boundsMin, boundsMax, quantized);
    const float4 world = mul(gHairProject.localToWorld, float4(local, 1.0));
    const float4 clip = mul(gHairProject.worldToClip, world);

    ProjectedPoint p;
    p.distance = clip.w;
    p.valid = clip.w > gHairProject.nearDistance;
    const float2 ndc = clip.xy / max(clip.w, 1e-6);
    p.pixel = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * float2(gHairProject.width, gHairProject.height);
    p.radiusWs = float((words.y >> 16) & 0xFFu) / 255.0 * gHairProject.maxRadius;
    return p;
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairProject(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairProject.strandCount)
    {
        return;
    }
    ByteAddressBuffer strands = (DescriptorHandle<ByteAddressBuffer>)gHairProject.strandsSrv;
    ByteAddressBuffer clusters = (DescriptorHandle<ByteAddressBuffer>)gHairProject.clustersSrv;
    RWByteAddressBuffer segments = (DescriptorHandle<RWByteAddressBuffer>)gHairProject.segmentsUav;

    const HairStrandGpu strand = strands.Load<HairStrandGpu>(id.x * kHairStrandStride);
    const uint pointCount = strand.packed & 0xFFu;
    // 本数 LOD(遠いグルームほど残す割合を下げる。ラスタが残した毛の被覆を 1 / 割合 倍する)。件数は変えない(長さ 0 で書く)。
    const bool dropped = strand.random >= gHairProject.lodKeep;
    const uint cluster = (strand.packed >> 8) & 0xFFFFu;
    const float3 boundsMin = clusters.Load<float3>(cluster * kHairClusterStride);
    const float3 boundsMax = clusters.Load<float3>(cluster * kHairClusterStride + 12);

    ProjectedPoint previous = ProjectPoint(strand.pointOffset, boundsMin, boundsMax);
    for (uint i = 1; i < pointCount; ++i)
    {
        const ProjectedPoint current = ProjectPoint(strand.pointOffset + i, boundsMin, boundsMax);
        HairScreenSegment s;
        s.packed = ((strand.pointOffset + i - 1) & 0x3FFFFFu) | (i == 1 ? (1u << 22) : 0u) | (i + 1 == pointCount ? (1u << 23) : 0u)
            | (min(uint(strand.random * 256.0), 255u) << 24);
        if (previous.valid && current.valid && !dropped)
        {
            s.p0 = previous.pixel;
            s.p1 = current.pixel;
            s.z0 = previous.distance;
            s.z1 = current.distance;
            // 幅(画素)= 直径 × 倍率 × 画素/単位 ÷ 視点距離。線分の中では一定(両端の平均)。
            const float diameterWs = (previous.radiusWs + current.radiusWs) * gHairProject.widthScale;
            s.width = diameterWs * gHairProject.pixelsPerUnitAtOne / (0.5 * (previous.distance + current.distance));
        }
        else
        {
            // 視点より手前に掛かる線分は描かない(長さ 0 = ラスタが捨てる)。
            s.p0 = float2(0.0, 0.0);
            s.p1 = float2(0.0, 0.0);
            s.z0 = 1.0;
            s.z1 = 1.0;
            s.width = 0.0;
        }
        segments.Store<HairScreenSegment>((strand.segmentOffset + i - 1) * kHairSegmentStride, s);
        previous = current;
    }
}
