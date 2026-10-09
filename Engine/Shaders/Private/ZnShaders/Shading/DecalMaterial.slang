module "ZnShaders.Shading.DecalMaterial";

// デカール(Blend Mode = Decal のマテリアル)の段。Docs/Design/Decal.md。
// G-Buffer 生成の直後(SSAO・ライティングより前)に、デカールの箱をラスタライズして G-Buffer の色・法線・粗さ/金属を書き換える。
//
//   DecalPrepareStage: G-Buffer 法線 + 深度のコピー(フルスクリーン MRT2)。
//     - 深度のコピー: 元の深度を read-only DSV(early-Z 棄却)に使いつつ、PS でワールド位置の復元に読むため
//       (同じサブリソースを DSV と SRV に同時に結ばない)。
//     - 法線のコピー: RG16F の oct 法線はハードウェアで混ぜられない → PS がコピーを decode → lerp → encode して全書きする
//       (重なったデカール同士はコピーが起点 = 先に描いたデカールの法線は見えない。既知の近似)。
//   DecalBoxVertexStage / DecalMaterialPixelStage<M>: 箱のインスタンス描画。PS は深度からワールド位置を復元 → デカールの
//     ローカルへ変換 → 箱の外は discard → マテリアル M を評価して、つないだ出力だけを混ぜる。投影はローカル -Z。
//     合成順は CPU の sortOrder 昇順(インスタンス順 = ブレンド順)。マテリアルが替わる所で C++ が描画を分ける。
//
// カリング: カメラが箱の外のデカールは表面 + 深度テスト GreaterEqual(reverse-Z)で描く = シーンの面が箱全体より手前
// (完全に隠れている)画素は early-Z で棄てられる。カメラが箱の中なら裏面 + テストなし(C++ が 2 組に分ける)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;   // WorldPositionFromUv
import ZnShaders.Core.Normal; // OctDecode / OctEncode

// パス定数(b2)。C++ は生成ミラー(gDecalConstantsCB)を充填し UploadPassConstants で渡す。
struct DecalPassConstants
{
    uint decalBufferIndex;   // DecalRecord の配列(raw SRV。112B / 個)
    uint firstDecal;         // この描画の先頭レコード index(SV_InstanceID に足す)
    uint depthIndex;         // 深度のコピー(R32F)の SRV(ワールド位置の復元)
    uint normalCopyIndex;    // 法線のコピー(RG16F oct)の SRV

    float2 invTargetSize;    // 1 / レンダーターゲットの寸法(SV_Position → UV)
    uint materialBufferIndex; // マテリアルのパラメータバッファ(raw SRV)
    float timeSeconds;       // 経過時間 秒(Time ノード)

    uint sourceNormalIndex;  // prepare 用: コピー元の G-Buffer 法線
    uint sourceDepthIndex;   // prepare 用: コピー元の深度
    float2 _pad1;
};
ConstantBuffer<DecalPassConstants> gDecalConstants : register(b2);

/** DecalMaterialPixelStage の writes(コンパイラがつないだ出力から決める)。 */
public static const uint kDecalWriteColor = 1u;             // Base Color → G-Buffer0
public static const uint kDecalWriteNormal = 2u;            // Normal → G-Buffer1
public static const uint kDecalWriteRoughnessMetallic = 4u; // Roughness / Metallic → G-Buffer2 の RG

// ---- デカールの記録(C++ GpuDecal 112B の写し。レイアウトは一致必須) ----

public struct DecalRecord
{
    public float3 position;
    public float opacity;
    public float3 basisRight;
    public float invEdgeFade;
    public float3 basisUp;
    public float cosAngleStart;
    public float3 basisForward;
    public float cosAngleEnd;
    public float3 halfExtents;
    public uint paramOffset;   // マテリアルのパラメータブロックの先頭(bytes)
    public float4 tint;        // デカールの色(マテリアルからは Vertex Color として見える)
    public uint instanceSeed;  // Per-Instance Random の種
};

public DecalRecord LoadDecal(uint index)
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
    d.paramOffset = buffer.Load(base + 76);
    d.tint = asfloat(buffer.Load4(base + 80));
    d.instanceSeed = buffer.Load(base + 96);
    return d;
}

// ---- prepare: G-Buffer 法線 + 深度のコピー(フルスクリーン MRT2) ----

public struct DecalPrepareOut
{
    public float2 normal : SV_Target0; // RG16F(oct そのまま)
    public float depth : SV_Target1;   // R32F
};

public DecalPrepareOut DecalPrepareStage(FullscreenVsOut input)
{
    const int3 pixel = int3(int2(input.position.xy), 0);
    Texture2D<float2> sourceNormal = (DescriptorHandle<Texture2D<float2>>)gDecalConstants.sourceNormalIndex;
    Texture2D<float> sourceDepth = (DescriptorHandle<Texture2D<float>>)gDecalConstants.sourceDepthIndex;
    DecalPrepareOut output;
    output.normal = sourceNormal.Load(pixel).xy;
    output.depth = sourceDepth.Load(pixel);
    return output;
}

// ---- 箱 ----

public struct DecalVsOut
{
    public float4 position : SV_Position;
    public nointerpolation uint decalIndex : TEXCOORD0;
};

public DecalVsOut DecalBoxVertexStage(uint vertexId, uint instanceId)
{
    // 単位立方体([-1,1]^3)。面は外向き・CCW(rhi の既定 frontCounterClockwise = true → cull Back = 外面を描く)。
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

public struct DecalPsOut
{
    public float4 baseColor : SV_Target0; // アルファブレンド(a = 混ぜる量。書かない出力は 0)
    public float2 normal : SV_Target1;    // ブレンドなし(PS 内で lerp 済みの oct を全書き)
    public float4 rm : SV_Target2;        // rg = 粗さ / 金属、a = 混ぜる量(PSO の書き込みは RG。b/a のクリアコートには触らない)
};

/**
* デカールのマテリアル M の評価と G-Buffer への合成。writes = kDecalWrite* の組(つないだ出力だけを書く。つないでいない出力は
* 混ぜる量 0 = 元のまま)。不透明度 = M の alpha(Alpha ピン)× 縁と角度のフェード × デカールの opacity × tint.a。
*
* マテリアルが見る文脈(Docs/Design/Decal.md §3.2): UV0 = 箱の投影の UV(ローカル x, -y → [0,1]。v は下向き)/ 法線 = デカールの
* 投影の逆(+forward)/ 接線フレーム = デカールの基底(+X = 右、+Y = UV の下向き = -up。Normal 出力はこの接線空間)/
* Vertex Color = デカールの tint / Object Position・Transform = デカールの中心と基底(大きさ 1)/ Object Bounds = 中心 0・extents /
* Per-Instance Random = デカールの種。
*/
public DecalPsOut DecalMaterialPixelStage<M : IMaterial>(DecalVsOut input, uint writes)
{
    const int3 pixel = int3(int2(input.position.xy), 0);
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gDecalConstants.depthIndex;
    const float depth = depthTex.Load(pixel);
    if (depth <= 0.0)
    {
        discard; // reverse-Z: 0 = 無限遠(空)。投影先が無い
    }

    const float2 screenUv = input.position.xy * gDecalConstants.invTargetSize;
    const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProj, screenUv, depth);

    const DecalRecord d = LoadDecal(input.decalIndex);
    const float3 rel = worldPos - d.position;
    const float3 local = float3(dot(rel, d.basisRight), dot(rel, d.basisUp), dot(rel, d.basisForward));
    const float3 absLocal = abs(local);
    if (any(absLocal > d.halfExtents))
    {
        discard; // 箱の外(面がデカールの体積を通っていない)
    }

    // 縁のフェード: 各軸の縁までの残り(m)の最小 × 1 / フェード幅。
    const float3 edge = (d.halfExtents - absLocal) * d.invEdgeFade;
    float weight = saturate(min(edge.x, min(edge.y, edge.z)));

    // 角度のフェード: 受け面の法線(コピー)と受け面の向き(+forward = 投影の逆)の cos で、側面への引き伸ばしを消す。
    Texture2D<float2> normalCopyTex = (DescriptorHandle<Texture2D<float2>>)gDecalConstants.normalCopyIndex;
    const float3 sceneNormal = OctDecode(normalCopyTex.Load(pixel).xy);
    const float cosAngle = dot(sceneNormal, d.basisForward);
    weight *= saturate((cosAngle - d.cosAngleEnd) / max(d.cosAngleStart - d.cosAngleEnd, 1.0e-4));
    if (weight <= 0.0)
    {
        discard;
    }

    // 投影 UV(ローカル xy → [0,1]。v は下向き = UV の top-left 規約)。
    const float2 decalUv = float2(local.x / d.halfExtents.x, -local.y / d.halfExtents.y) * 0.5 + 0.5;

    SurfaceContext ctx;
    ctx.positionWS = worldPos;
    ctx.normalWS = d.basisForward;
    ctx.uv0 = decalUv;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - worldPos);
    ctx.uv0Ddx = ddx(decalUv);
    ctx.uv0Ddy = ddy(decalUv);
    ctx.positionDdxWS = ddx(worldPos);
    ctx.positionDdyWS = ddy(worldPos);
    ctx.time = gDecalConstants.timeSeconds;
    // bitangent = w · cross(N, T) = w · cross(forward, right) = w · up。UV の +Y(下向き)= -up なので w = -1。
    ctx.tangentWS = float4(d.basisRight, -1.0);
    ctx.color0 = d.tint;
    ctx.uv1 = decalUv;
    ctx.uv1Ddx = ctx.uv0Ddx;
    ctx.uv1Ddy = ctx.uv0Ddy;
    // 列ベクトル規約のモデル行列(列 = 基底・最後の列 = 中心)。大きさ 1 = ローカルの単位はワールドと同じ m。
    const float4x4 model = float4x4(
        float4(d.basisRight.x, d.basisUp.x, d.basisForward.x, d.position.x),
        float4(d.basisRight.y, d.basisUp.y, d.basisForward.y, d.position.y),
        float4(d.basisRight.z, d.basisUp.z, d.basisForward.z, d.position.z),
        float4(0.0, 0.0, 0.0, 1.0));
    ctx.localToWorld = LocalToWorldFromModel(model);
    ctx.objectBoundsCenter = float3(0.0, 0.0, 0.0);
    ctx.objectBoundsExtent = d.halfExtents;
    ctx.instanceRandom = InstanceRandomFromSeed(d.instanceSeed);
    ctx.exposure = ResolveViewExposure(gViewParams);

    ByteAddressBuffer paramsBuffer = (DescriptorHandle<ByteAddressBuffer>)gDecalConstants.materialBufferIndex;
    const M.ParameterType params = paramsBuffer.Load<M.ParameterType>(d.paramOffset);
    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);

    const float alpha = saturate(weight * surface.alpha * d.opacity * d.tint.a);
    if (alpha <= 0.0)
    {
        discard;
    }

    DecalPsOut output;
    output.baseColor = float4(surface.baseColor, (writes & kDecalWriteColor) != 0u ? alpha : 0.0);
    // 法線は混ぜたものを全書きする(書かないときは元のまま = コピーをそのまま書き戻す)。
    float3 outNormal = sceneNormal;
    if ((writes & kDecalWriteNormal) != 0u)
    {
        outNormal = normalize(lerp(sceneNormal, normalize(surface.normalWS), alpha));
    }
    output.normal = OctEncode(outNormal);
    output.rm = float4(saturate(surface.roughness), saturate(surface.metallic), 0.0,
        (writes & kDecalWriteRoughnessMetallic) != 0u ? alpha : 0.0);
    return output;
}
