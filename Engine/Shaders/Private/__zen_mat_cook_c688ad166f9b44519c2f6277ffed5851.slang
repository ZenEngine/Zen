import ZnShaders.Shading.VisBufferResolve;
// Auto-generated material (Slang)
import ZnShaders.Scene.ZenMaterial;

public struct GeneratedMaterialParams
{
    public uint Texture;
};

public struct GeneratedMaterial : IMaterial
{
    typedef GeneratedMaterialParams ParameterType;

    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public MaterialSurface evalSurface(SurfaceContext ctx, GeneratedMaterialParams params)
    {
    float4 n0 = sampleBindless2D(ctx, params.Texture);  // Texture Sample
    float3 n1 = n0.rgb;  // Texture Sample
    float3 n2 = float3(0.0);
    MaterialSurface surface;
    surface.baseColor = n1;
    surface.normalWS = ctx.normalWS;
    surface.roughness = 0.5;
    surface.metallic = 0.0;
    surface.emissive = n2;
    surface.alpha = 1.0;
    return surface;
    }
}

[shader("pixel")]
GBufferOut PsMaterialResolve(VisBufferResolveVsOut input)
{
    return VisBufferResolvePixelStage<GeneratedMaterial>(input);
}
