// 髪の太陽の層付きシャドウタイル(Deep Opacity Map。Yuksel & Keyser 2008。Docs/Design/StrandHair.md §6.3)。エンジン専用。
// タイル = (グルームのインスタンス, 太陽)ごとに 1 枚。太陽の向きからインスタンスの境界球に合わせた正射影で、
//   (1) 最前面の髪の深度(光の進行方向の距離)と、(2) そこから奥へ向かう 4 層の不透明度(層の境界は手前から layerDepth × 1, 2, 4, 8)
// を持つ。受ける側(ZnShaders/Shading/HairShadow.slang の HairSunShadow)は受光点の深度で層を補間して「手前の髪の不透明度」を得る。
// 段:
//   1. CsHairShadowClear  : タイルの深度(uint の最大)と層の和(0)を空にする
//   2. CsHairShadowDepth  : ストランド 1 本 = 1 スレッド。線分をタイルへ投影し、通るテクセルに深度の最小を書く(InterlockedMin)
//   3. CsHairShadowLayers : 同じ走査で、受光点より奥の層へ不透明度を足す(固定小数点の InterlockedAdd。層は累積 = 奥の層ほど多い)
//   4. CsHairShadowResolve: 深度 → R32F のアトラス、層の和 → RGBA16_UNORM のアトラス(1 − exp(−和))
// 線分の幅は max(真の幅, 1 テクセル)。1 テクセル未満の毛は幅の比で不透明度を下げる(積分した遮りを保つ)。
import ZnShaders.Scene.HairGroom;

static const uint kHairShadowLayerCount = 4;
static const float kHairShadowFixedScale = 1024.0; // 不透明度の固定小数点(1 = 1024)
static const float kHairShadowNoDepth = 3.0e38;

struct HairShadowConstants
{
    float4x4 localToWorld;   // グルームの空間 → ワールド

    float3 tileOrigin;       // タイルの原点(ワールド。u = v = 0・深度 0 の角)
    float invExtentWs;       // 1 / タイルの一辺(ワールド)
    float3 axisU;            // タイルの u 軸(ワールド。単位)
    float layerDepthWs;      // 層 0 の厚み(ワールド)。層の境界は × 1, 2, 4, 8
    float3 axisV;
    float opacity;           // 幅 1 テクセルの毛 1 本の不透明度(影の濃さ)
    float3 axisW;            // 光の進行方向(深度の軸。単位)
    float texelWs;           // 1 テクセルの一辺(ワールド)

    uint pointsSrv;          // raw: 量子化した点
    uint strandsSrv;         // raw: HairStrandGpu[]
    uint clustersSrv;        // raw: クラスタの境界箱
    uint strandCount;

    uint depthUav;           // RW raw: uint[tileSize²](深度の最小。float のビット)
    uint layersUav;          // RW raw: uint[tileSize² × 4](層の和。固定小数点)
    uint depthAtlasUav;      // RWTexture2D<float>(アトラス)
    uint layersAtlasUav;     // RWTexture2D<float4>(アトラス)

    uint tileSize;           // タイルの一辺(テクセル)
    uint atlasOffsetX;       // このタイルのアトラス上の原点
    uint atlasOffsetY;
    float maxRadius;         // 半径の量子化の基準(m)

    float widthScale;        // 幅の倍率(GroomComponent)
    float lodKeep;           // 本数の間引き(乱数 ≥ lodKeep は描かない。残した毛の不透明度を 1/lodKeep 倍)
    float _pad0;
    float _pad1;
};
ConstantBuffer<HairShadowConstants> gHairShadow : register(b2);

// ---- 1. クリア(1 スレッド = 1 テクセル)----
[numthreads(256, 1, 1)]
[shader("compute")]
void CsHairShadowClear(uint3 id : SV_DispatchThreadID)
{
    const uint texelCount = gHairShadow.tileSize * gHairShadow.tileSize;
    if (id.x >= texelCount)
    {
        return;
    }
    RWByteAddressBuffer depth = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.depthUav;
    RWByteAddressBuffer layers = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.layersUav;
    depth.Store(id.x * 4, 0xFFFFFFFFu);
    layers.Store4(id.x * 16, uint4(0, 0, 0, 0));
}

// ---- 線分の走査 ----
struct TilePoint
{
    float2 texel;  // タイルのテクセル座標(中心 = 整数 + 0.5)
    float depth;   // 光の進行方向の距離(タイルの原点から)
    float radius;  // 半径(ワールド)
};

TilePoint ProjectToTile(ByteAddressBuffer points, uint pointIndex, float3 boundsMin, float3 boundsMax)
{
    float radius;
    const float3 local = DecodeHairPoint(points, pointIndex, boundsMin, boundsMax, gHairShadow.maxRadius, radius);
    const float3 world = mul(gHairShadow.localToWorld, float4(local, 1.0)).xyz;
    const float3 relative = world - gHairShadow.tileOrigin;
    TilePoint p;
    p.texel = float2(dot(relative, gHairShadow.axisU), dot(relative, gHairShadow.axisV)) * gHairShadow.invExtentWs * float(gHairShadow.tileSize);
    p.depth = dot(relative, gHairShadow.axisW);
    p.radius = radius;
    return p;
}

// 線分のテクセルを 1 歩ずつ訪ねる(長い方の軸に沿って 1 テクセル。幅 1 テクセルの線)。
interface IHairShadowTexelVisitor
{
    void Visit(uint2 texel, float depth, float alpha);
};

void WalkSegment<TVisitor : IHairShadowTexelVisitor>(inout TVisitor visitor, TilePoint a, TilePoint b, float alpha)
{
    const float2 axis = b.texel - a.texel;
    const bool xMajor = abs(axis.x) >= abs(axis.y);
    const float majorA = xMajor ? a.texel.x : a.texel.y;
    const float majorB = xMajor ? b.texel.x : b.texel.y;
    const float minorA = xMajor ? a.texel.y : a.texel.x;
    const float majorLength = abs(majorB - majorA);
    const float slope = majorLength > 1e-6 ? (xMajor ? axis.y / axis.x : axis.x / axis.y) : 0.0;
    const int last = int(gHairShadow.tileSize) - 1;
    const int first = max(int(floor(min(majorA, majorB))), 0);
    const int end = min(int(floor(max(majorA, majorB))), last);
    for (int major = first; major <= end; ++major)
    {
        const float t = majorLength > 1e-6 ? saturate((float(major) + 0.5 - majorA) / (majorB - majorA)) : 0.0;
        const float minor = minorA + (float(major) + 0.5 - majorA) * slope;
        const int minorIndex = int(floor(minor));
        if (minorIndex < 0 || minorIndex > last)
        {
            continue;
        }
        const uint2 texel = xMajor ? uint2(uint(major), uint(minorIndex)) : uint2(uint(minorIndex), uint(major));
        visitor.Visit(texel, lerp(a.depth, b.depth, t), alpha);
    }
}

// ストランド 1 本の線分を順に訪ねる(深度と層で同じ走査)。
void WalkStrand<TVisitor : IHairShadowTexelVisitor>(inout TVisitor visitor, uint strandIndex)
{
    ByteAddressBuffer points = (DescriptorHandle<ByteAddressBuffer>)gHairShadow.pointsSrv;
    ByteAddressBuffer strands = (DescriptorHandle<ByteAddressBuffer>)gHairShadow.strandsSrv;
    ByteAddressBuffer clusters = (DescriptorHandle<ByteAddressBuffer>)gHairShadow.clustersSrv;
    const HairStrandGpu strand = LoadHairStrand(strands, strandIndex);
    if (strand.random >= gHairShadow.lodKeep)
    {
        return; // 本数の間引き
    }
    const float keepInverse = 1.0 / max(gHairShadow.lodKeep, 1.0 / 256.0);
    float3 boundsMin, boundsMax;
    LoadHairClusterBounds(clusters, HairStrandCluster(strand), boundsMin, boundsMax);
    const uint pointCount = HairStrandPointCount(strand);
    TilePoint previous = ProjectToTile(points, strand.pointOffset, boundsMin, boundsMax);
    for (uint i = 1; i < pointCount; ++i)
    {
        const TilePoint current = ProjectToTile(points, strand.pointOffset + i, boundsMin, boundsMax);
        // 幅(テクセル)= 直径 × 倍率 / テクセルの一辺。1 テクセル未満は不透明度を幅の比で下げる(線は常に 1 テクセル幅で描く)。
        const float widthTexels = (previous.radius + current.radius) * gHairShadow.widthScale / gHairShadow.texelWs;
        const float alpha = saturate(gHairShadow.opacity * min(widthTexels, 1.0) * keepInverse);
        WalkSegment(visitor, previous, current, alpha);
        previous = current;
    }
}

// ---- 2. 深度の最小(1 スレッド = 1 ストランド)----
struct DepthVisitor : IHairShadowTexelVisitor
{
    void Visit(uint2 texel, float depth, float alpha)
    {
        RWByteAddressBuffer depthBuffer = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.depthUav;
        depthBuffer.InterlockedMin((texel.y * gHairShadow.tileSize + texel.x) * 4, asuint(max(depth, 0.0)));
    }
};

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairShadowDepth(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairShadow.strandCount)
    {
        return;
    }
    DepthVisitor visitor;
    WalkStrand(visitor, id.x);
}

// ---- 3. 層の和(1 スレッド = 1 ストランド)----
// 層 k の境界 = 最前面 + layerDepth × 2^k(k = 0..3)。断片の深度がどの層に入るかを決め、その層から奥の全層へ足す(累積)。
uint LayerOfDepth(float relativeDepth)
{
    const float t = relativeDepth / max(gHairShadow.layerDepthWs, 1e-6);
    return t < 1.0 ? 0u : (t < 2.0 ? 1u : (t < 4.0 ? 2u : 3u));
}

struct LayerVisitor : IHairShadowTexelVisitor
{
    void Visit(uint2 texel, float depth, float alpha)
    {
        RWByteAddressBuffer depthBuffer = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.depthUav;
        RWByteAddressBuffer layers = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.layersUav;
        const uint index = texel.y * gHairShadow.tileSize + texel.x;
        const float front = asfloat(depthBuffer.Load(index * 4));
        const uint layer = LayerOfDepth(max(depth - front, 0.0));
        const uint fixed = uint(alpha * kHairShadowFixedScale + 0.5);
        for (uint k = layer; k < kHairShadowLayerCount; ++k)
        {
            layers.InterlockedAdd((index * kHairShadowLayerCount + k) * 4, fixed);
        }
    }
};

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairShadowLayers(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairShadow.strandCount)
    {
        return;
    }
    LayerVisitor visitor;
    WalkStrand(visitor, id.x);
}

// ---- 4. アトラスへ(1 スレッド = 1 テクセル)----
[numthreads(16, 16, 1)]
[shader("compute")]
void CsHairShadowResolve(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairShadow.tileSize || id.y >= gHairShadow.tileSize)
    {
        return;
    }
    RWByteAddressBuffer depthBuffer = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.depthUav;
    RWByteAddressBuffer layers = (DescriptorHandle<RWByteAddressBuffer>)gHairShadow.layersUav;
    RWTexture2D<float> depthAtlas = (DescriptorHandle<RWTexture2D<float>>)gHairShadow.depthAtlasUav;
    RWTexture2D<float4> layersAtlas = (DescriptorHandle<RWTexture2D<float4>>)gHairShadow.layersAtlasUav;
    const uint index = id.y * gHairShadow.tileSize + id.x;
    const uint depthBits = depthBuffer.Load(index * 4);
    const uint4 sums = layers.Load4(index * kHairShadowLayerCount * 4);
    const uint2 atlasTexel = uint2(gHairShadow.atlasOffsetX, gHairShadow.atlasOffsetY) + id.xy;
    depthAtlas[atlasTexel] = depthBits == 0xFFFFFFFFu ? kHairShadowNoDepth : asfloat(depthBits);
    // 透過率 = Π(1 − α) ≈ exp(−Σα)。不透明度 = 1 − 透過率。
    layersAtlas[atlasTexel] = 1.0 - exp(-float4(sums) / kHairShadowFixedScale);
}
