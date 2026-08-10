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
// インターポラント署名(MeshVsOut)/G-Buffer 出力(GBufferOut)は純型モジュールへ分離し再公開する
// (別頂点経路の VS が b0 衝突なしで同一署名を生成できるように)。
__exported import ZnShaders.Shading.MaterialInterpolants;

// b0: ルート32bit定数。C++ MeshFeature.cpp の push 定数(生成ミラー gMeshPushConstantsCB)と一致(80B = 20 dword)。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;   // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex; // 共有マテリアルパラメータバッファ(raw SRV)
    uint gMaterialParamOffset; // この draw のパラメータブロック先頭(bytes)
};

// 頂点ステージ共通処理(bindless 頂点 pull: 32B = pos3 + normal3 + uv2)。
public MeshVsOut MeshMaterialVertexStage(uint vertexId)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes;
    const MeshVertex v = LoadMeshVertex(vertices, base);
    const float3 localPosition = v.position;
    const float3 localNormal = v.normal;
    const float2 uv = v.uv;

    const float4 worldPosition = mul(gModel, float4(localPosition, 1.0));

    MeshVsOut output;
    output.position = mul(gViewParams.viewProj, worldPosition);
    output.normalWS = mul((float3x3)gModel, localNormal);
    output.uv0 = uv;
    output.positionWS = worldPosition.xyz;
    return output;
}

// ピクセルステージ共通処理。マテリアル M のパラメータをパラメータバッファから読み、
// evalSurface の結果を G-Buffer へパックする。
// 注意: MaterialSurface.emissive / alpha は現状の G-Buffer レイアウトに置き場が無く未使用
// (emissive はシーンカラー直書きの forward 追記パス、alpha は透過パスが入った時点で消費する)。
public GBufferOut MeshMaterialPixelStage<M : IMaterial>(MeshVsOut input)
{
    DescriptorHandle<ByteAddressBuffer> paramsHandle = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    ByteAddressBuffer paramsBuffer = paramsHandle;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gMaterialParamOffset);

    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = normalize(input.normalWS);
    ctx.uv0 = input.uv0;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - input.positionWS);
    // スクリーン微分: ラスタ経路は真のインターポラントの ddx/ddy(HW quad 微分)= 正確。
    // VisBuffer リゾルブ側はバリセントリックの解析的微分で同フィールドを充填する(境界汚染なし)。
    ctx.uv0Ddx = ddx(input.uv0);
    ctx.uv0Ddy = ddy(input.uv0);
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);

    M material;
    // アルファテストはテンプレート側で discard する(生成マテリアルの evalSurface には焼かれていない)。
    // Opaque(usesAlphaTest=false)はコンパイル時に消える。
    if (M.usesAlphaTest && !material.alphaTestPasses(ctx, params))
    {
        discard;
    }
    const MaterialSurface surface = material.evalSurface(ctx, params);

    GBufferOut o;
    o.baseColor = float4(surface.baseColor, 1.0);
    o.normal = OctEncode(normalize(surface.normalWS));
    o.rm = float2(surface.roughness, surface.metallic);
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

    M material;
    if (M.usesAlphaTest && !material.alphaTestPasses(ctx, params))
    {
        discard;
    }

    return length(input.positionWS - gMaterialShadowDistance.lightPosition) * gMaterialShadowDistance.invRange;
}
