// deferred G-Buffer デカール。G-Buffer 生成直後(まだ誰も読んでいない区間)に、デカールのボックスを
// ラスタライズして albedo / 法線 / roughness・metallic を書き換える。
//
//   VsDecalPrepare/PsDecalPrepare: G-Buffer 法線+深度のコピー(フルスクリーン MRT2)。
//     - 深度コピー: 元の深度を read-only DSV(early-Z 棄却)として使いつつ PS でワールド復元に読むため
//       (同一サブリソースの DSV+SRV 同時バインドを避ける)。
//     - 法線コピー: RG16F oct 法線は HW ブレンド不可 → PS が copy を decode → lerp → re-encode して
//       ブレンド無しで全書きする(重なったデカール同士は copy 起点=先行デカールの法線は見えない既知の近似)。
//   VsDecalBox/PsDecal: ボックスのインスタンス描画。ローカル [-1,1]^3 を halfExtents でスケールし、
//     PS が深度からワールド位置を復元 → デカールローカルへ変換 → 箱外 discard → 投影 UV でサンプル。
//     投影方向はローカル -Z(forward 基底の逆)。合成順は CPU の sortOrder 昇順(インスタンス順=ブレンド順)。
//
// カリング: カメラが箱外のデカールは frontface + 深度テスト GreaterEqual(reverse-Z)で描く=シーン面が
// 箱全体より手前(完全遮蔽)のピクセルが early-Z で棄却される。カメラが箱内のものは backface +
// テスト無しへフォールバック(C++ 側が 2 ドローに分割。firstDecal で範囲を渡す)。

import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;   // WorldPositionFromUv
import ZnShaders.Core.Normal; // OctDecode / OctEncode

// パス定数(b2)。C++ は生成ミラー(.g.h の gDecalConstantsCB)を充填し UploadPassConstants で供給する。
struct DecalPassConstants
{
    uint decalBufferIndex;   // GpuDecal レコード配列(raw SRV。112B/個)
    uint firstDecal;         // この draw の先頭レコード index(SV_InstanceID に加算)
    uint depthIndex;         // 深度コピー(R32F)の SRV(ワールド復元用)
    uint normalCopyIndex;    // 法線コピー(RG16F oct)の SRV

    float2 invTargetSize;    // 1 / レンダーターゲット寸法(SV_Position → UV)
    float2 _pad0;

    uint sourceNormalIndex;  // prepare 用: コピー元 G-Buffer 法線
    uint sourceDepthIndex;   // prepare 用: コピー元深度
    float2 _pad1;
};
ConstantBuffer<DecalPassConstants> gDecalConstants : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp。
SamplerState gDecalLinearClamp : register(s2);

static const uint kInvalidIndex = 0xFFFFFFFF;

//----------------------------------------------------------------------
// GPU デカールレコード(C++ GpuDecal 112B のミラー。レイアウトは一致必須)
//----------------------------------------------------------------------

struct DecalRecord
{
    float3 position;
    float opacity;
    float3 basisRight;
    float invEdgeFade;
    float3 basisUp;
    float cosAngleStart;
    float3 basisForward;
    float cosAngleEnd;
    float3 halfExtents;
    uint albedoSrv;
    float4 tint;
    uint normalSrv;
    uint ormSrv;
};

DecalRecord LoadDecal(uint index)
{
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)gDecalConstants.decalBufferIndex;
    const uint base = index * 112;
    DecalRecord d;
    d.position = asfloat(buffer.Load3(base + 0));
    d.opacity = asfloat(buffer.Load(base + 12));
    d.basisRight = asfloat(buffer.Load3(base + 16));
    d.invEdgeFade = asfloat(buffer.Load(base + 28));
    d.basisUp = asfloat(buffer.Load3(base + 32));
    d.cosAngleStart = asfloat(buffer.Load(base + 44));
    d.basisForward = asfloat(buffer.Load3(base + 48));
    d.cosAngleEnd = asfloat(buffer.Load(base + 60));
    d.halfExtents = asfloat(buffer.Load3(base + 64));
    d.albedoSrv = buffer.Load(base + 76);
    d.tint = asfloat(buffer.Load4(base + 80));
    d.normalSrv = buffer.Load(base + 96);
    d.ormSrv = buffer.Load(base + 100);
    return d;
}

//----------------------------------------------------------------------
// prepare: G-Buffer 法線+深度のコピー(フルスクリーン MRT2)
//----------------------------------------------------------------------

[shader("vertex")]
FullscreenVsOut VsDecalPrepare(uint vertexId : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(vertexId);
}

struct DecalPrepareOut
{
    float2 normal : SV_Target0; // RG16F(oct そのままコピー)
    float depth : SV_Target1;   // R32F
};

[shader("pixel")]
DecalPrepareOut PsDecalPrepare(FullscreenVsOut input)
{
    const int3 pixel = int3(int2(input.position.xy), 0);
    Texture2D<float2> sourceNormal = (DescriptorHandle<Texture2D<float2>>)gDecalConstants.sourceNormalIndex;
    Texture2D<float> sourceDepth = (DescriptorHandle<Texture2D<float>>)gDecalConstants.sourceDepthIndex;
    DecalPrepareOut output;
    output.normal = sourceNormal.Load(pixel).xy;
    output.depth = sourceDepth.Load(pixel);
    return output;
}

//----------------------------------------------------------------------
// decal box
//----------------------------------------------------------------------

struct DecalVsOut
{
    float4 position : SV_Position;
    nointerpolation uint decalIndex : TEXCOORD0;
};

[shader("vertex")]
DecalVsOut VsDecalBox(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    // 単位立方体([-1,1]^3)。面は外向き・CCW(rhi 既定 frontCounterClockwise=true → cull Back=外面描画)。
    static const float3 kCorners[8] = {
        float3(-1, -1, -1), float3(1, -1, -1), float3(1, 1, -1), float3(-1, 1, -1),
        float3(-1, -1, 1), float3(1, -1, 1), float3(1, 1, 1), float3(-1, 1, 1),
    };
    static const uint kIndices[36] = {
        4, 5, 6, 4, 6, 7, // +Z
        1, 0, 3, 1, 3, 2, // -Z
        0, 4, 7, 0, 7, 3, // -X
        5, 1, 2, 5, 2, 6, // +X
        3, 7, 6, 3, 6, 2, // +Y
        0, 1, 5, 0, 5, 4, // -Y
    };

    const uint decalIndex = gDecalConstants.firstDecal + instanceId;
    const DecalRecord d = LoadDecal(decalIndex);
    const float3 local = kCorners[kIndices[vertexId]];
    const float3 world = d.position
        + d.basisRight * (local.x * d.halfExtents.x)
        + d.basisUp * (local.y * d.halfExtents.y)
        + d.basisForward * (local.z * d.halfExtents.z);

    DecalVsOut output;
    output.position = mul(gViewParams.viewProj, float4(world, 1.0));
    output.decalIndex = decalIndex;
    return output;
}

struct DecalPsOut
{
    float4 baseColor : SV_Target0; // 通常のアルファブレンド
    float2 normal : SV_Target1;    // ブレンド無し(PS 内で lerp 済みの oct を全書き)
    float4 rm : SV_Target2;        // rg=roughness/metallic、a=ブレンド係数(PSO の writeMask = RG。b/a のクリアコートには触らない)
};

[shader("pixel")]
DecalPsOut PsDecal(DecalVsOut input)
{
    const int3 pixel = int3(int2(input.position.xy), 0);
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gDecalConstants.depthIndex;
    const float depth = depthTex.Load(pixel);
    if (depth <= 0.0)
    {
        discard; // reverse-Z: 0 = 無限遠(スカイ)。投影先ジオメトリなし
    }

    const float2 uv = input.position.xy * gDecalConstants.invTargetSize;
    const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProj, uv, depth);

    const DecalRecord d = LoadDecal(input.decalIndex);
    const float3 rel = worldPos - d.position;
    const float3 local = float3(dot(rel, d.basisRight), dot(rel, d.basisUp), dot(rel, d.basisForward));
    const float3 absLocal = abs(local);
    if (any(absLocal > d.halfExtents))
    {
        discard; // 箱外(サーフェスがデカール体積を貫いていない)
    }

    // エッジフェード: 各軸の縁までの残距離(m)の最小 × 1/フェード幅。
    const float3 edge = (d.halfExtents - absLocal) * d.invEdgeFade;
    float weight = saturate(min(edge.x, min(edge.y, edge.z)));

    // 角度フェード: 面法線(コピー)と受け面方向(+forward=投影の逆)の cos で側面の引き伸ばしを消す。
    Texture2D<float2> normalCopyTex = (DescriptorHandle<Texture2D<float2>>)gDecalConstants.normalCopyIndex;
    const float3 sceneNormal = OctDecode(normalCopyTex.Load(pixel).xy);
    const float cosAngle = dot(sceneNormal, d.basisForward);
    weight *= saturate((cosAngle - d.cosAngleEnd) / max(d.cosAngleStart - d.cosAngleEnd, 1.0e-4));
    if (weight <= 0.0)
    {
        discard;
    }

    // 投影 UV(ローカル xy → [0,1]。v は下向き=UV top-left 規約)。
    const float2 decalUv = float2(local.x / d.halfExtents.x, -local.y / d.halfExtents.y) * 0.5 + 0.5;

    // albedo(a=形状マスク)。未設定なら色は書かない(mask はフェードのみ)。
    const bool hasAlbedo = d.albedoSrv != kInvalidIndex;
    float3 color = d.tint.rgb;
    float mask = 1.0;
    if (hasAlbedo)
    {
        // デカールはインスタンス描画 = PS の wave に複数デカールが混ざる(nonuniform 必須。normal/orm も同じ)。
        Texture2D<float4> albedoTex = nonuniform((DescriptorHandle<Texture2D<float4>>)d.albedoSrv);
        const float4 albedo = albedoTex.Sample(gDecalLinearClamp, decalUv);
        color = albedo.rgb * d.tint.rgb;
        mask = albedo.a;
    }
    const float alpha = saturate(weight * mask * d.opacity * d.tint.a);
    if (alpha <= 0.0)
    {
        discard;
    }

    DecalPsOut output;
    output.baseColor = float4(color, hasAlbedo ? alpha : 0.0);

    // 法線: copy を decode → デカール法線(タンジェント空間 → デカール基底)と lerp → re-encode 全書き。
    // タンジェント基底: T=+right(u 方向)、B=-up(v は下向き)、N=+forward(受け面向き)。
    float3 outNormal = sceneNormal;
    if (d.normalSrv != kInvalidIndex)
    {
        Texture2D<float4> normalTex = nonuniform((DescriptorHandle<Texture2D<float4>>)d.normalSrv);
        // z は xy から再構成する(UnpackNormalMap)。cook 既定の BC5 は B チャンネルが無く、
        // xyz*2-1 で直接展開すると z=-1(面の内側向き)に化けてデカール法線が反転する。
        const float3 tangentNormal = UnpackNormalMap(normalTex.Sample(gDecalLinearClamp, decalUv).xy);
        const float3 decalNormal = normalize(
            tangentNormal.x * d.basisRight - tangentNormal.y * d.basisUp + tangentNormal.z * d.basisForward);
        outNormal = normalize(lerp(sceneNormal, decalNormal, alpha));
    }
    output.normal = OctEncode(outNormal);

    // ORM(g=roughness / b=metallic)。未設定なら a=0 で R/M を書き換えない。
    float2 rm = float2(0.5, 0.0);
    float rmAlpha = 0.0;
    if (d.ormSrv != kInvalidIndex)
    {
        Texture2D<float4> ormTex = nonuniform((DescriptorHandle<Texture2D<float4>>)d.ormSrv);
        const float4 orm = ormTex.Sample(gDecalLinearClamp, decalUv);
        rm = float2(orm.g, orm.b);
        rmAlpha = alpha;
    }
    output.rm = float4(rm, 0.0, rmAlpha);
    return output;
}
