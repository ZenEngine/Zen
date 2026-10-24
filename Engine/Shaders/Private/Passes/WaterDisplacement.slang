// **水面変位パーティクル**(Docs/Design/River.md §11。GDC 2023 Photon Water の displacement particles)。
// Effect の Renderer(Kind = WaterDisplacement)の粒を、カメラ中心の世界 XZ の窓(水面変位バッファ = R16F の高さ m)へ
// 真上からの正射影で平らな板として加算で描く(R = 高さ m / G = 泡の濃度 φ)。水のシェーダ(川)がこのバッファの高さで頂点を変位させ、勾配で法線を傾ける
// = 波紋・航跡。粒の位置・色・大きさは表示 SoA(EffectSprite と同じレイアウト)から読む。
//   - 大きさ: 半径 = 0.5 × Size.x × sizeScale(m)
//   - 振幅: Color.a × amplitudeScale(m。負にもできる = 窪み)
//   - 形(profile): 0 = 盛り上がり(中心が高い滑らかな丘)/ 1 = 輪(縁に波頭・内側に谷 = 広がる波紋)
//   - 泡: Color.a × foamScale(負 = 泡を消す)。盛り上がりは丘の形、輪は波頭にだけ乗る = 白い輪
// 表示 SoA は直接読む(EffectSprite の b0 は使わない = パス定数 b2 だけで完結)。

/** パス定数(b2)。C++ は生成ミラー(Passes/WaterDisplacement.VsWaterDisplacement.g.h)。 */
struct WaterDisplacementConstants
{
    uint displayBuffer;   // 表示 SoA の bindless index
    uint positionOffset;  // float3
    uint colorOffset;     // float4
    uint sizeOffset;      // float2
    float windowOriginX;  // 窓の (-x, -z) 角(ワールド m)
    float windowOriginZ;
    float windowInvSize;  // 1 / 窓の辺長(m)
    float sizeScale;
    float amplitudeScale; // m
    uint profile;         // 0 盛り上がり / 1 輪
    float foamScale;      // 泡の濃度(負 = 消す)
    uint _pad1;
};
ConstantBuffer<WaterDisplacementConstants> gWaterDisplacement : register(b2);

struct WaterDisplacementVsOut
{
    float4 position : SV_Position;
    float2 corner : TEXCOORD0;   // −1..1(板の中の位置)
    float amplitude : TEXCOORD1; // m
    float foam : TEXCOORD2;
};

[shader("vertex")]
WaterDisplacementVsOut VsWaterDisplacement(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer display = (DescriptorHandle<ByteAddressBuffer>)gWaterDisplacement.displayBuffer;
    const float3 center = asfloat(display.Load3(gWaterDisplacement.positionOffset + instanceId * 12u));
    const float4 color = asfloat(display.Load4(gWaterDisplacement.colorOffset + instanceId * 16u));
    const float2 size = asfloat(display.Load2(gWaterDisplacement.sizeOffset + instanceId * 8u));
    const float radius = 0.5 * size.x * gWaterDisplacement.sizeScale;

    static const float2 kCorners[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };
    const float2 corner = kCorners[vertexId % 6u];
    const float2 xz = center.xz + corner * radius;
    // 窓の uv(u = +X・v = +Z)→ NDC(y は v を下向きに = テクスチャの行)。
    const float2 uv = (xz - float2(gWaterDisplacement.windowOriginX, gWaterDisplacement.windowOriginZ)) * gWaterDisplacement.windowInvSize;

    WaterDisplacementVsOut o;
    o.position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.corner = corner;
    o.amplitude = color.a * gWaterDisplacement.amplitudeScale;
    o.foam = color.a * gWaterDisplacement.foamScale;
    return o;
}

[shader("pixel")]
float2 PsWaterDisplacement(WaterDisplacementVsOut input) : SV_Target
{
    const float r = length(input.corner);
    if (r >= 1.0)
    {
        discard;
    }
    float shape;
    float foamShape;
    if (gWaterDisplacement.profile == 1u)
    {
        // 輪: 縁寄り(r 0.75)に波頭、その内側(r 0.5)に谷。外縁と中心で 0。泡は波頭に乗る。
        const float edge = saturate((1.0 - r) * 6.0);
        const float crest = exp(-((r - 0.75) * (r - 0.75)) / 0.012) * edge;
        const float trough = exp(-((r - 0.5) * (r - 0.5)) / 0.012) * edge;
        shape = crest - 0.6 * trough;
        foamShape = crest;
    }
    else
    {
        // 盛り上がり: (1 − r²)²(縁で 0・傾きも 0)。
        const float t = 1.0 - r * r;
        shape = t * t;
        foamShape = shape;
    }
    return float2(input.amplitude * shape, input.foam * foamShape);
}
