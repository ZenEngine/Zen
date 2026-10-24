// テスト専用(RendererTests の RtSurfaceBakeCacheTest)。cook を介さずにレイトレのヒット面の焼き(Docs/Design/RtSurfaceBake.md)を
// 確かめるマテリアル。値は UV・パラメータ・Time から決まり、CPU の期待値と比べられる。参照されない限り PSO 化されない。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.MaterialSurfaceBake;

struct RtSurfaceBakeTestParams
{
    float3 tint;          // ベースカラー = tint × (u, v, 1)
    float emissiveScale;  // 発光.r
};

struct RtSurfaceBakeTestMaterial : IMaterial
{
    typedef RtSurfaceBakeTestParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    override float evalAmbientOcclusion(SurfaceContext ctx, RtSurfaceBakeTestParams params)
    {
        return 0.5;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, RtSurfaceBakeTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = params.tint * float3(ctx.uv0.x, ctx.uv0.y, 1.0);
        surface.normalWS = ctx.normalWS;
        surface.roughness = ctx.uv0.x;
        surface.metallic = 0.25;
        surface.emissive = float3(params.emissiveScale, ctx.time, 0.0);
        surface.alpha = 1.0;
        return surface;
    }
};

[numthreads(8, 8, 1)]
[shader("compute")]
void CsRtSurfaceBakeTest(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    MaterialSurfaceBakeComputeStage<RtSurfaceBakeTestMaterial>(dispatchThreadId.xy);
}

// 発光だけの材質(GI に焼いた発光が入るかの検証)。ベースカラー 0.5・発光 = tint × emissiveScale。
// パラメータの先頭 16B は既定マテリアル(GpuMaterial)の baseColor と重なる = ラスタは既定のパイプラインで tint 色に描かれる。
struct RtSurfaceBakeGlowMaterial : IMaterial
{
    typedef RtSurfaceBakeTestParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, RtSurfaceBakeTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 1.0;
        surface.metallic = 0.0;
        surface.emissive = params.tint * params.emissiveScale;
        surface.alpha = 1.0;
        return surface;
    }
};

// マスクの材質(所在の解析が無くても焼いた A.a でレイが抜けるかの検証)。emissiveScale >= 1 なら残る・それ未満なら抜ける。
struct RtSurfaceBakeMaskMaterial : IMaterial
{
    typedef RtSurfaceBakeTestParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = true;

    override bool alphaTestPasses(SurfaceContext ctx, RtSurfaceBakeTestParams params)
    {
        return params.emissiveScale >= 1.0;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, RtSurfaceBakeTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = params.tint;
        surface.normalWS = ctx.normalWS;
        surface.roughness = 1.0;
        surface.metallic = 0.0;
        surface.emissive = float3(0.0, 0.0, 0.0);
        surface.alpha = 1.0;
        return surface;
    }
};

[numthreads(8, 8, 1)]
[shader("compute")]
void CsRtSurfaceBakeGlowTest(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    MaterialSurfaceBakeComputeStage<RtSurfaceBakeGlowMaterial>(dispatchThreadId.xy);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsRtSurfaceBakeMaskTest(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    MaterialSurfaceBakeComputeStage<RtSurfaceBakeMaskMaterial>(dispatchThreadId.xy);
}
