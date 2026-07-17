// メッシュ G-Buffer 描画のエントリ群。共通処理は MeshMaterial モジュール(テンプレート)にあり、
// ここでは頂点エントリと「既定マテリアル」のピクセルエントリを定義する。
// グラフ由来のマテリアルは、エディタの MaterialCooker が同じテンプレートに GeneratedMaterial を
// 差し込んだ PS を cook 時にコンパイルする(このファイルの PsMeshGBufferDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.Material;

[shader("vertex")]
MeshVsOut VsMeshGBufferMaterial(uint vertexId : SV_VertexID)
{
    return MeshMaterialVertexStage(vertexId);
}

// 既定マテリアルのパラメータ(32B)。C++ ZnRenderer/GpuMaterial.h と一致させること。
// グラフ未割当の slot・palette 等の procedural マテリアルはこのレコードで描く。
public struct DefaultMaterialParams
{
    public float4 baseColor;
    public float roughness;
    public float metallic;
    public uint albedoTextureIndex;  // bindless SRV(0xFFFFFFFF = 無し)
    public uint normalTextureIndex;  // 予約(現状未使用)
};

// 固定 PBR の既定マテリアル(定数色 × 任意のアルベドテクスチャ)。
struct DefaultMaterial : IMaterial
{
    typedef DefaultMaterialParams ParameterType;

    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, DefaultMaterialParams params)
    {
        float3 albedo = params.baseColor.rgb;
        if (params.albedoTextureIndex != 0xFFFFFFFF)
        {
            albedo *= sampleBindless2D(ctx, params.albedoTextureIndex).rgb; // 解析的勾配で SampleGrad
        }

        MaterialSurface surface;
        surface.baseColor = albedo;
        surface.normalWS = ctx.normalWS;
        surface.roughness = params.roughness;
        surface.metallic = params.metallic;
        surface.emissive = 0.0;
        surface.alpha = params.baseColor.a;
        return surface;
    }
};

[shader("pixel")]
GBufferOut PsMeshGBufferDefault(MeshVsOut input)
{
    return MeshMaterialPixelStage<DefaultMaterial>(input);
}
