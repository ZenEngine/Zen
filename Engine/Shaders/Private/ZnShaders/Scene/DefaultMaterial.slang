// 既定マテリアル(グラフ未割当・palette 等の procedural マテリアル)の単一定義。
// MeshGBuffer(レガシー raster)と VisBufferResolve の両パスが import する(pass ファイル同士は import
// できないため、ここに置く)。グラフ由来のマテリアルは cook が GeneratedMaterial を同じ IMaterial として焼く。
module "ZnShaders.Scene.DefaultMaterial";

import ZnShaders.Scene.ZenMaterial;

// 既定マテリアルのパラメータ(32B)。C++ ZnRenderer/GpuMaterial.h と一致させること。
public struct DefaultMaterialParams
{
    public float4 baseColor;
    public float roughness;
    public float metallic;
    public uint albedoTextureIndex;  // bindless SRV(0xFFFFFFFF = 無し)
    public uint normalTextureIndex;  // 予約(現状未使用)
};

// 固定 PBR の既定マテリアル(定数色 × 任意のアルベドテクスチャ)。
public struct DefaultMaterial : IMaterial
{
    public typedef DefaultMaterialParams ParameterType;

    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public MaterialSurface evalSurface(SurfaceContext ctx, DefaultMaterialParams params)
    {
        float3 albedo = params.baseColor.rgb;
        if (params.albedoTextureIndex != 0xFFFFFFFF)
        {
            albedo *= sampleBindless2D(ctx, params.albedoTextureIndex).rgb; // 解析的勾配で SampleGrad
        }

        // 頂点カラー(glTF の既定マテリアル = baseColor × COLOR_0。持たないメッシュは白 = 従来と同じ。VertexColorUv1.md §3.4)。
        albedo *= ctx.color0.rgb;

        MaterialSurface surface;
        surface.baseColor = albedo;
        surface.normalWS = ctx.normalWS;
        surface.roughness = params.roughness;
        surface.metallic = params.metallic;
        surface.emissive = 0.0;
        surface.alpha = params.baseColor.a * ctx.color0.a;
        return surface;
    }
};
