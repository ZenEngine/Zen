import ZnShaders.Shading.Material;
// Auto-generated material (Slang)
import ZnShaders.Scene.ZenMaterial;

public struct GeneratedMaterialParams
{
// フィールド名は宣言順の連番(p0.. / t0..)。表示名は意図的にここへ出さない —
// リネームで生成ソースが変わると SourceHash が動き PSO 同一性が壊れるため。
// 表示名との対応は cook 産物のパラメータ表を参照。
    public float p0;
    public uint t0;
};

public struct GeneratedMaterial : IMaterial
{
    typedef GeneratedMaterialParams ParameterType;

    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = true;

    public MaterialSurface evalSurface(SurfaceContext ctx, GeneratedMaterialParams params)
    {
    float4 n2 = sampleBindless2D(ctx, params.t0);  // Texture Sample
    float3 n3 = n2.rgb;  // Texture Sample
    float3 n4 = float3(0.0);
    MaterialSurface surface;
    surface.baseColor = n3;
    surface.normalWS = ctx.normalWS;
    surface.roughness = 0.301511;
    surface.metallic = 0.0;
    surface.emissive = n4;
    surface.alpha = 1.0;
    return surface;
    }

    public override bool alphaTestPasses(SurfaceContext ctx, GeneratedMaterialParams params)
    {
    float4 n0 = sampleBindless2D(ctx, params.t0);  // Texture Sample
    float n1 = n0.a;  // Texture Sample
    return !(n1 < params.p0);  // Masked(アルファテスト。NaN は不合格側)
    }
}

[shader("pixel")]
GBufferOut PsMaterial(MeshVsOut input)
{
    return MeshMaterialPixelStage<GeneratedMaterial>(input);
}
