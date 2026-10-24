// 髪(ストランド)の太い毛のハードウェア経路(Docs/Design/StrandHair.md §4.6)。エンジン専用。
//
// 画面上の幅が minWidth(画素)以上の線分を、不透明の四角形として描く(深度テスト・深度書き込みあり)。
// 視点のすぐ近くの毛は 1 本が多くの画素を覆い、奥の毛をほぼ隠す: 層へ 1 画素ずつ入れるより、深度バッファで隠す方が安い。
// 縁は画素単位(被覆の式は使わない)。この経路で描いた線分は、ソフトウェアのラスタ(Passes/HairRaster.slang)が同じしきい値で捨てる。
//   - 入力は投影済みの線分(HairScreenSegment)と点ごとの色。頂点バッファは無い(SV_VertexID: 線分 × 6 頂点)。
//   - 折れ曲がりの継ぎ目は、四角形を軸方向へ幅の半分だけ伸ばして埋める(不透明なので重なっても結果は変わらない)。
//     ストランドの端(根・先)は伸ばさない。
//   - 深度はソフトウェアのラスタと同じく、端点の視点距離から作る。
import ZnShaders.Core.View; // UvToNdc / ScreenVelocityFromReprojection

// 画面へ投影した線分(32B。Passes/HairRaster.slang と同じ並び)。
struct HairScreenSegment
{
    float2 p0;
    float2 p1;
    float z0;
    float z1;
    float width;
    uint packed;
};
static const uint kHairSegmentStride = 32;
static const uint kHairColorStride = 16;
static const uint kHairSegmentPointMask = 0x3FFFFFu;
static const uint kHairSegmentRoot = 1u << 22;
static const uint kHairSegmentTip = 1u << 23;
static const uint kInvalidResourceIndex = 0xFFFFFFFF;

struct HairThickConstants
{
    float4x4 clipToCurClip;  // ジッタ入りの現クリップ → ジッタ無しの現クリップ(速度だけが使う)
    float4x4 clipToPrevClip; // ジッタ入りの現クリップ → 前フレームのクリップ(インスタンスの動き込み)

    uint segmentsSrv;        // raw: HairScreenSegment[]
    uint colorsSrv;          // raw: float4[](点ごとの色。無効 = 白)
    float minWidth;          // これ以上の幅(画素)の線分だけ描く
    float _pad0;

    float invWidth;          // 1 / 画面の大きさ(画素)
    float invHeight;
    float depthLinearizeMul; // depth = add − mul / viewZ
    float depthLinearizeAdd;
};
ConstantBuffer<HairThickConstants> gHairThick : register(b2);

struct HairThickVsOut
{
    float4 position : SV_Position;
    noperspective float3 color : COLOR0; // 画面上で線形(ソフトウェアのラスタと同じ補間)
};

[shader("vertex")]
HairThickVsOut VsHairThick(uint id : SV_VertexID)
{
    HairThickVsOut output;
    output.position = float4(-2.0, -2.0, 0.0, 1.0); // 描かない線分 = 6 頂点とも同じ点(面積 0)
    output.color = float3(0.0, 0.0, 0.0);

    ByteAddressBuffer segments = (DescriptorHandle<ByteAddressBuffer>)gHairThick.segmentsSrv;
    const uint segmentIndex = id / 6u;
    const HairScreenSegment s = segments.Load<HairScreenSegment>(segmentIndex * kHairSegmentStride);
    const float2 axis = s.p1 - s.p0;
    const float lengthSq = dot(axis, axis);
    if (lengthSq < 1e-10 || s.width < gHairThick.minWidth)
    {
        return output;
    }
    // 三角形 2 枚(0,1,2 / 2,1,3)。bit0 = 軸方向(0 = 根側 / 1 = 先側)、bit1 = 幅方向。
    static const uint kCorners[6] = { 0u, 1u, 2u, 2u, 1u, 3u };
    const uint corner = kCorners[id % 6u];
    const float u = float(corner & 1u);
    const float v = float(corner >> 1) * 2.0 - 1.0;

    const float2 direction = axis * rsqrt(lengthSq);
    const float2 normal = float2(-direction.y, direction.x);
    const float halfWidth = s.width * 0.5;
    const bool isRoot = (s.packed & kHairSegmentRoot) != 0;
    const bool isTip = (s.packed & kHairSegmentTip) != 0;
    const float2 start = s.p0 - direction * (isRoot ? 0.0 : halfWidth);
    const float2 end = s.p1 + direction * (isTip ? 0.0 : halfWidth);
    const float2 pixel = lerp(start, end, u) + normal * (v * halfWidth);
    const float viewDistance = lerp(s.z0, s.z1, u);

    const float2 ndc = UvToNdc(pixel * float2(gHairThick.invWidth, gHairThick.invHeight));
    const float depth = gHairThick.depthLinearizeAdd - gHairThick.depthLinearizeMul / viewDistance;
    output.position = float4(ndc * viewDistance, depth * viewDistance, viewDistance);

    if (gHairThick.colorsSrv != kInvalidResourceIndex)
    {
        ByteAddressBuffer colors = (DescriptorHandle<ByteAddressBuffer>)gHairThick.colorsSrv;
        const uint pointIndex = (s.packed & kHairSegmentPointMask) + (corner & 1u);
        output.color = colors.Load<float3>(pointIndex * kHairColorStride);
    }
    else
    {
        output.color = float3(1.0, 1.0, 1.0);
    }
    return output;
}

[shader("pixel")]
float4 PsHairThick(HairThickVsOut input) : SV_Target0
{
    return float4(input.color, 1.0);
}

struct HairThickTargets
{
    float4 color : SV_Target0;
    float2 velocity : SV_Target1;
};

// 速度も書く版(速度バッファがあるフレーム)。合成の速度(Passes/HairComposite.slang)と同じ式。
[shader("pixel")]
HairThickTargets PsHairThickVelocity(HairThickVsOut input)
{
    HairThickTargets output;
    output.color = float4(input.color, 1.0);
    const float2 ndc = UvToNdc(input.position.xy * float2(gHairThick.invWidth, gHairThick.invHeight));
    output.velocity = ScreenVelocityFromReprojection(ndc, input.position.z, gHairThick.clipToCurClip, gHairThick.clipToPrevClip);
    return output;
}
