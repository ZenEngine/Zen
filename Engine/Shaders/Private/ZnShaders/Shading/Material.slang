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

// b0: ルート32bit定数。C++ MeshFeature.cpp の push 定数(生成ミラー gMeshPushConstantsCB)と一致(80B = 20 dword)。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;   // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex; // 共有マテリアルパラメータバッファ(raw SRV)
    uint gMaterialParamOffset; // この draw のパラメータブロック先頭(bytes)
};

public struct MeshVsOut
{
    public float4 position : SV_Position;
    public float3 normalWS : NORMAL0;
    public float2 uv0 : TEXCOORD0;
    public float3 positionWS : TEXCOORD1;
};

// 頂点ステージ共通処理(bindless 頂点 pull: 32B = pos3 + normal3 + uv2)。
public MeshVsOut MeshMaterialVertexStage(uint vertexId)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * 32;
    const float3 localPosition = asfloat(vertices.Load3(base));
    const float3 localNormal = asfloat(vertices.Load3(base + 12));
    const float2 uv = asfloat(vertices.Load2(base + 24));

    const float4 worldPosition = mul(gModel, float4(localPosition, 1.0));

    MeshVsOut output;
    output.position = mul(gViewParams.viewProj, worldPosition);
    output.normalWS = mul((float3x3)gModel, localNormal);
    output.uv0 = uv;
    output.positionWS = worldPosition.xyz;
    return output;
}

// 法線を 2 成分へ octahedral 符号化する(RG16F に格納)。
float2 SignNotZero(float2 v)
{
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

float2 OctEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    float2 e = (n.z >= 0.0) ? n.xy : ((1.0 - abs(n.yx)) * SignNotZero(n.xy));
    return e * 0.5 + 0.5;
}

public struct GBufferOut
{
    public float4 baseColor : SV_Target0; // RGBA8 : アルベド
    public float2 normal : SV_Target1;    // RG16F : octahedral 法線
    public float2 rm : SV_Target2;        // RG8   : roughness, metallic
};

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

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);

    GBufferOut o;
    o.baseColor = float4(surface.baseColor, 1.0);
    o.normal = OctEncode(normalize(surface.normalWS));
    o.rm = float2(surface.roughness, surface.metallic);
    return o;
}
