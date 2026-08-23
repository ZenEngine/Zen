// メッシュ G-Buffer 描画のエントリ群。共通処理は MeshMaterial モジュール(テンプレート)にあり、
// ここでは頂点エントリと「既定マテリアル」のピクセルエントリを定義する。
// グラフ由来のマテリアルは、エディタの MaterialCooker が同じテンプレートに GeneratedMaterial を
// 差し込んだ PS を cook 時にコンパイルする(このファイルの PsMeshGBufferDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.Material;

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

// 既定マテリアル(usesVertexStage=false)の共有 VS。WPO 付き生成マテリアルは cook が
// MeshMaterialVertexStage<GeneratedMaterial> を差し込んだ専用 VS(VsMaterial)を焼く。
[shader("vertex")]
MeshVsOut VsMeshGBufferMaterial(uint vertexId : SV_VertexID)
{
    return MeshMaterialVertexStage<DefaultMaterial>(vertexId);
}

[shader("pixel")]
GBufferOut PsMeshGBufferDefault(MeshVsOut input)
{
    return MeshMaterialPixelStage<DefaultMaterial>(input);
}

// 半透明 forward の既定 PS(cook 産 forward PS の欠落/生成失敗のフォールバック)。
// マゼンタ 50% =「見えるが明らかに壊れている」。出力は premultiplied 契約
// (rgb は opacity 乗算済み・a = 被覆率)。ブレンドステートは PSO 側で
// color = One/InvSrcAlpha・alpha = Zero/One に固定される(MaterialShaderCache)。
[shader("pixel")]
float4 PsMeshForwardDefault(MeshVsOut input) : SV_Target0
{
    const float opacity = 0.5;
    return float4(float3(1.0, 0.0, 1.0) * opacity, opacity);
}
