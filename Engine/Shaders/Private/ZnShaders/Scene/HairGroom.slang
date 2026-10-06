// グルーム(ストランドの髪)の GPU データの読み方(Docs/Design/StrandHair.md §2.2 / §3)。投影・影・密度のパスが共有する。
// C++ の HairPackedPoint / HairStrandGpu / HairClusterBoundsGpu(ZnRenderer/HairFeature.h)と同じ並び。
module "ZnShaders.Scene.HairGroom";

public static const uint kHairPointStride = 8;    // 量子化した点(x, y, z 16bit / 半径 8bit / u 8bit)
public static const uint kHairStrandStride = 16;
public static const uint kHairClusterStride = 24; // クラスタの境界箱(float3 min, float3 max)

public struct HairStrandGpu
{
    public uint pointOffset;    // 点バッファの中の先頭(この頂点 LOD)
    public uint segmentOffset;  // 線分バッファの中の先頭(= それより前のストランドの線分の数の和)
    public uint packed;         // bit0..7 = 点の数(2 以上)/ bit8..23 = クラスタ番号
    public float random;        // ストランド乱数 [0, 1)
};

public uint HairStrandPointCount(HairStrandGpu strand)
{
    return strand.packed & 0xFFu;
}

public uint HairStrandCluster(HairStrandGpu strand)
{
    return (strand.packed >> 8) & 0xFFFFu;
}

public HairStrandGpu LoadHairStrand(ByteAddressBuffer strands, uint strandIndex)
{
    return strands.Load<HairStrandGpu>(strandIndex * kHairStrandStride);
}

/** クラスタの境界箱(点の量子化の基準)。 */
public void LoadHairClusterBounds(ByteAddressBuffer clusters, uint cluster, out float3 boundsMin, out float3 boundsMax)
{
    boundsMin = clusters.Load<float3>(cluster * kHairClusterStride);
    boundsMax = clusters.Load<float3>(cluster * kHairClusterStride + 12);
}

/** 点の復号: グルームの空間の位置と半径(ワールド単位。maxRadius = 半径の量子化の基準)。 */
public float3 DecodeHairPoint(ByteAddressBuffer points, uint pointIndex, float3 boundsMin, float3 boundsMax, float maxRadius, out float radius)
{
    const uint2 words = points.Load2(pointIndex * kHairPointStride);
    const float3 quantized = float3(float(words.x & 0xFFFFu), float(words.x >> 16), float(words.y & 0xFFFFu)) / 65535.0;
    radius = float((words.y >> 16) & 0xFFu) / 255.0 * maxRadius;
    return lerp(boundsMin, boundsMax, quantized);
}
