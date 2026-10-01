module "ZnShaders.Shading.Material";

// メッシュ描画のマテリアルテンプレート。頂点フェッチ/変換と G-Buffer パッキングを共通化し、
// マテリアル固有のシェーディング(IMaterial.evalSurface)をジェネリクスで差し込む。
//
// 消費者は 2 種:
//  - エンジン組み込み(MeshGBufferMaterial.slang): 既定マテリアル(DefaultMaterial)のエントリを定義
//  - エディタの MaterialCooker: グラフから生成した GeneratedMaterial を差し込んだ PS を cook 時に
//    Zen-ShaderCompiler でコンパイルし、DXIL を .znasset(bulk)へ格納する
//
// パラメータは可変長のマテリアルパラメータバッファ(raw SRV)から Load<T> で読む。
// レイアウトは自然パッキング(float=4B/float2=8B/float3=12B/float4=16B/uint=4B、宣言順)で、
// C# MaterialCooker がブロブを構築し、C++ MaterialSystem が offset を割り当てる。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Core.Normal;
import ZnShaders.Shading.Subsurface; // G-Buffer0 alpha のシェーディングモデル符号化
import ZnShaders.Shading.Foliage;    // 植生モデルの符号化(同じ alpha の別帯)
import ZnShaders.Shading.ClearCoat;  // クリアコートの符号化(alpha の印 + G-Buffer2 b/a)
import ZnShaders.Shading.GBufferEmissive; // G-Buffer3(エミッシブ + マテリアル AO)と Unlit の印
import ZnShaders.Shading.SpecularAa; // 幾何スペキュラ AA(未解像の法線分散 → 粗さ)
// インターポラント署名(MeshVsOut)/G-Buffer 出力(GBufferOut)は純型モジュールへ分離し再公開する
// (別頂点経路の VS が b0 衝突なしで同一署名を生成できるように)。
__exported import ZnShaders.Shading.MaterialInterpolants;

// b0: ルート32bit定数。C++ MeshFeature.cpp の push 定数(生成ミラー gMeshPushConstantsCB)と一致(96B = 24 dword)。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;   // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex; // 共有マテリアルパラメータバッファ(raw SRV)
    uint gMaterialParamOffset; // この draw のパラメータブロック先頭(bytes)
    // 経過時間 秒(SurfaceContext.time)。per-view でなく push に載せる理由: 同じ packet を使う
    // シャドウパスの b1 が GPU フィット時にフィットバッファ直指し(viewProj 以外は読めない)のため。
    float gTimeSeconds;
    uint gPrevVertexBufferIndex; // 水面 forward の velocity 用: 前フレーム頂点(ping-pong VB)。0 = 無し(静止扱い)
    uint gMaterialFlags;       // bit0 = TwoSided(裏面で法線を反転。PSO は cull None)。MeshMaterialBinding.twoSided
    // 幾何スペキュラ AA の強度(0 = 無効。CVar r.SpecularAA / r.SpecularAA.Strength)。
    // 旧 _pad0 の位置をそのまま使う = 96B / 24 dword のレイアウトは不変。
    float gSpecularAaStrength;
};

// 頂点ステージ共通処理(bindless 頂点 pull: 16B パック = pos + tangent frame + normal + uv)。
// M.usesVertexStage のマテリアル(WPO = Position Offset 接続)は evalVertex のオブジェクト空間
// オフセットを頂点位置へ足してから変換する(パラメータはピクセルと同じブロックを b0 経由で読む)。
// 法線は再計算しない(オフセット面の傾き変化は法線に出ない = 既知の近似)。
// usesVertexStage=false ではブロック読みごと消える(コンパイル時定数分岐)= 既存 VS とコード同一。
public MeshVsOut MeshMaterialVertexStage<M : IMaterial>(uint vertexId)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes;
    const MeshVertex v = LoadMeshVertex(vertices, base);
    float3 localPosition = v.position;
    const float3 localNormal = v.normal;
    const float2 uv = v.uv;

    if (M.usesVertexStage)
    {
        DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
        ByteAddressBuffer paramsBuffer = paramsHandle;
        M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

        VertexContext vctx;
        vctx.positionOS = localPosition;
        vctx.normalOS = localNormal;
        vctx.uv0 = uv;
        vctx.time = gTimeSeconds;

        M material;
        localPosition += material.evalVertex(vctx, params).positionOffsetOS;
    }

    const float4 worldPosition = mul(gModel, float4(localPosition, 1.0));

    MeshVsOut output;
    output.position = mul(gViewParams.viewProj, worldPosition);
    // 法線は反変 = M^-T で変換する(位置と同じ 3x3 だと非一様スケールで歪む。normalize は PS 側の補間後)。
    // transpose の行 = gModel の列なので、列のクロス積 3 本で余因子行列(det·M^-T)を逆行列なしに作れる
    // (せん断を含む合成変換でも正しい)。**鏡映(det<0)では余因子は法線を内側へ向けてしまう**ので det の符号を掛けて
    // M^-T の向きに戻す(= |det|·M^-T。大きさは normalize で消える)。glTF NegativeScaleTest の白い球が暗くなる不具合
    // (GltfFeatureTests.md)。
    const float3x3 modelColumns = transpose((float3x3)gModel); // 行 i = gModel の列 i
    const float determinantSign =
        (dot(cross(modelColumns[0], modelColumns[1]), modelColumns[2]) < 0.0) ? -1.0 : 1.0;
    output.normalWS = (cross(modelColumns[1], modelColumns[2]) * localNormal.x
        + cross(modelColumns[2], modelColumns[0]) * localNormal.y
        + cross(modelColumns[0], modelColumns[1]) * localNormal.z) * determinantSign;
    output.uv0 = uv;
    output.positionWS = worldPosition.xyz;
    // 接線は共変 = 位置と同じ 3x3。w(handedness)は鏡映(det<0)で bitangent 復元
    // (w·cross(N,T))の向きが反転するため det 符号を掛ける。w == 0(接線なし)は 0 のまま伝わる。
    output.tangentWS = float4(mul((float3x3)gModel, v.tangent.xyz), v.tangent.w * determinantSign);
    return output;
}

// ピクセルステージ共通処理。マテリアル M のパラメータをパラメータバッファから読み、
// evalSurface の結果を G-Buffer へパックする。
// MaterialSurface.emissive は G-Buffer3 の rgb へ(GBufferEmissiveAoUnlit.md)。alpha は不透明では未使用(透過パスが消費する)。
public GBufferOut MeshMaterialPixelStage<M : IMaterial>(MeshVsOut input)
{
    return MeshMaterialPixelStage<M>(input, true);
}

// isFrontFace = SV_IsFrontFace。TwoSided(gMaterialFlags bit0)のマテリアルは裏面で法線を視線側へ反転する
// (PSO は cull None)。片面マテリアルは cull Back なので常に表 = 反転なし。
public GBufferOut MeshMaterialPixelStage<M : IMaterial>(MeshVsOut input, bool isFrontFace)
{
    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    const bool flipNormal = ((gMaterialFlags & 0x1u) != 0) && !isFrontFace;
    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS) * (flipNormal ? -1.0 : 1.0);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - input.positionWS);
    // スクリーン微分: ラスタ経路は真のインターポラントの ddx/ddy(HW quad 微分)= 正確。
    // VisBuffer リゾルブ側はバリセントリックの解析的微分で同フィールドを充填する(境界汚染なし)。
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;

    M material;
    // アルファテストはテンプレート側で discard する(生成マテリアルの evalSurface には焼かれていない)。
    // Opaque(usesAlphaTest=false)はコンパイル時に消える。
    if (M.usesAlphaTest && !material.alphaTestPasses(ctx, params))
    {
        discard;
    }
    const MaterialSurface surface = material.evalSurface(ctx, params);

    GBufferOut o;
    // alpha = シェーディングモデル(1.0 = 既定 / <0.5 = サブサーフェス+厚み / [0.5,0.75] = 植生+透過量 / 192/255 = クリアコート /
    // 224/255 = Unlit)。
    const float2 clearCoat = material.evalClearCoat(ctx, params);
    const bool unlit = material.isUnlit();
    o.baseColor = float4(surface.baseColor, EncodeShadingModelGBufferAlpha(
        material.evalSubsurfaceThickness(ctx, params), material.evalFoliageTranslucency(ctx, params), clearCoat.x, unlit));
    o.emissive = EncodeGBufferEmissive(surface.emissive, material.evalAmbientOcclusion(ctx, params), unlit);
    o.normal = OctEncode(normalize(surface.normalWS));
    // 幾何スペキュラ AA: 三角形内で法線がこのピクセル幅ぶん振れる量を粗さへ畳む。ラスタ経路の
    // quad はヘルパーレーンも同じプリミティブなので、暗黙 ddx/ddy がそのまま正しい微分になる。
    // 入力は**補間頂点法線**(ctx.normalWS)= VisBuffer リゾルブが解析的に出せるのと同じ量にして
    // 両経路の見た目を一致させる(法線マップ由来の分散は cook 側の mip フィルタで別途扱う)。
    // b/a = クリアコートの量/粗さ(非コートは 0/0)。コートの粗さにも同じ AA を掛ける(最もちらつきやすい層)。
    const float3 normalDdx = ddx(ctx.normalWS);
    const float3 normalDdy = ddy(ctx.normalWS);
    o.rm = EncodeGBufferRoughnessMetallic(FilterRoughnessGeometric(surface.roughness, normalDdx, normalDdy,
        gSpecularAaStrength), surface.metallic, FilterClearCoatGeometric(clearCoat, normalDdx, normalDdy, gSpecularAaStrength));
    return o;
}

// シャドウ深度用ピクセルステージ(Masked マテリアル)。出力は無く、alphaTestPasses による
// discard だけが目的(マスク式以外の生成コードはリンクされない)。
// VS は MeshMaterialVertexStage を共用(b1 = ライト viewProj。ShadowDepth.slang と同じ差し替え規約)。
// 注意: b1 は GPU フィット時にフィットバッファの 256B ブロックを直指しするため、ここでは
// gViewParams を **viewProj 以外読まない**(VS の viewProj 読みは offset 0 = 契約内)。
// viewDirWS は定数で埋める(マスク評価に視線は不要。gViewParams.cameraWorldPos を読まないため)。
public void MeshMaterialShadowPixelStage<M : IMaterial>(MeshVsOut input)
{
    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = float3(0.0, 0.0, 1.0);
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;

    M material;
    if (M.usesAlphaTest && !material.alphaTestPasses(ctx, params))
    {
        discard;
    }
}

// ポイントライト距離マップ用パス定数(b2)。Passes/ShadowDistance.slang の
// ShadowDistancePassConstants と**同一レイアウト**(C++ は同じ gShadowDistanceCB ミラーで充填し、
// b2 は root CBV = PSO 差し替えを跨いで共有される)。
struct MaterialShadowDistancePassConstants
{
    float3 lightPosition; // ライトのワールド位置
    float invRange;       // 1 / 減衰半径(距離の正規化)
};
ConstantBuffer<MaterialShadowDistancePassConstants> gMaterialShadowDistance : register(b2);

// ポイントライト距離マップ用ピクセルステージ(Masked)。マスク評価(alphaTestPasses → discard)後、
// PsShadowDistance と同じ正規化距離を返す。VS は MeshMaterialVertexStage 共用(b1 = 面ごとの viewProj)。
// gViewParams は viewProj 以外読まない規約(シャドウ depth 版と同じ)。
public float MeshMaterialShadowDistancePixelStage<M : IMaterial>(MeshVsOut input)
{
    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = float3(0.0, 0.0, 1.0);
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;

    M material;
    if (M.usesAlphaTest && !material.alphaTestPasses(ctx, params))
    {
        discard;
    }

    return length(input.positionWS - gMaterialShadowDistance.lightPosition) * gMaterialShadowDistance.invRange;
}

// 半透明 forward 用ピクセルステージ(Translucent/Additive)。TAA 前の HDR シーンカラーへ
// premultiplied で合成される(PSO 側ブレンド = color One/InvSrcAlpha・alpha Zero/One 固定)。
// Phase A は unlit: baseColor + emissive と alpha(=opacity)だけを消費する(roughness/metallic/
// normal は lit 化 = forward+ の共有純関数切り出しまで未使用)。additive は「alpha を 0 で出す」
// だけの差で、ブレンドステートは共通 = PSO は 1 本(TranslucencyPass.md §3)。
// アルファテストは行わない(Opacity Mask は Masked 専用。半透明の抜きは opacity 0 で表現する)。
/** メッシュの画素の表面評価(forward 段の共通部。b0 のパラメータ位置と時刻はこのモジュールが持つ)。 */
public MaterialSurface MeshMaterialSurface<M : IMaterial>(MeshVsOut input)
{
    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - input.positionWS);
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;

    M material;
    return material.evalSurface(ctx, params);
}

public float4 MeshMaterialForwardPixelStage<M : IMaterial>(MeshVsOut input, bool additive)
{
    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - input.positionWS);
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);

    const float opacity = saturate(surface.alpha);
    const float3 color = (surface.baseColor + surface.emissive) * opacity; // premultiplied 契約
    return float4(color, additive ? 0.0 : opacity);
}
