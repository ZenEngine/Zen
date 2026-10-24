// テスト専用(RendererTests の DecalMaterialTest)。cook を介さずにデカールのマテリアルの段(Docs/Design/Decal.md)を
// 確かめるマテリアル。値は CPU の期待値と比べられる。参照されない限り PSO 化されない。
//   色 = Vertex Color(= デカールの tint)の rgb / 粗さ 0.9・金属 0.7 / 法線 = 接線空間の (0.6, 0, 0.8) / 不透明度 1。
// エントリごとに「書く出力」を変える(つないだ出力だけを書く意味論の確認)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.DecalMaterial;

struct DecalTestParams
{
    uint unused;
};

struct DecalTestMaterial : IMaterial
{
    typedef DecalTestParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, DecalTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = ctx.color0.rgb;
        surface.normalWS = TangentToWorldVector(ctx, float3(0.6, 0.0, 0.8));
        surface.roughness = 0.9;
        surface.metallic = 0.7;
        surface.emissive = float3(0.0, 0.0, 0.0);
        surface.alpha = 1.0;
        return surface;
    }
};

[shader("pixel")]
DecalPsOut PsDecalTestColor(DecalVsOut input)
{
    return DecalMaterialPixelStage<DecalTestMaterial>(input, kDecalWriteColor);
}

[shader("pixel")]
DecalPsOut PsDecalTestRoughnessMetallic(DecalVsOut input)
{
    return DecalMaterialPixelStage<DecalTestMaterial>(input, kDecalWriteRoughnessMetallic);
}

[shader("pixel")]
DecalPsOut PsDecalTestNormal(DecalVsOut input)
{
    return DecalMaterialPixelStage<DecalTestMaterial>(input, kDecalWriteNormal);
}
