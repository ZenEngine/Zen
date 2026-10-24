// テスト専用(RendererTests)。cook を介さずに G-Buffer3(エミッシブ + マテリアル AO)と Unlit の印を
// 両方の書き手(MeshGBuffer のラスタ PS / VisBuffer リゾルブ CS)で検証するためのマテリアル
// (Docs/Design/GBufferEmissiveAoUnlit.md §3)。パス同士は import できないので両エントリが共有するここに置く。
// 参照されない限り PSO 化されない(実行時コストなし)。パラメータは読まない(マテリアルバッファ無しで描ける)。
module "ZnShaders.Scene.GBufferTestMaterials";

import ZnShaders.Scene.ZenMaterial;

public struct GBufferTestParams
{
    public uint _unused;
};

// エミッシブ (0.25, 0.5, 2.0)・マテリアル AO 0.25 の既定シェーディング。
public struct GBufferTestEmissiveAoMaterial : IMaterial
{
    public typedef GBufferTestParams ParameterType;
    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public override float evalAmbientOcclusion(SurfaceContext ctx, GBufferTestParams params)
    {
        return 0.25;
    }

    public MaterialSurface evalSurface(SurfaceContext ctx, GBufferTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 0.5;
        surface.metallic = 0.0;
        surface.emissive = float3(0.25, 0.5, 2.0);
        surface.alpha = 1.0;
        return surface;
    }
};

// Unlit: 色 (0.75, 0.5, 0.125)。AO を返しても Unlit では 1 に固定される(G-Buffer3 a)。
public struct GBufferTestUnlitMaterial : IMaterial
{
    public typedef GBufferTestParams ParameterType;
    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public override bool isUnlit()
    {
        return true;
    }

    public override float evalAmbientOcclusion(SurfaceContext ctx, GBufferTestParams params)
    {
        return 0.25;
    }

    public MaterialSurface evalSurface(SurfaceContext ctx, GBufferTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 0.5;
        surface.metallic = 0.0;
        surface.emissive = float3(0.75, 0.5, 0.125);
        surface.alpha = 1.0;
        return surface;
    }
};

// 頂点カラー / UV1 の結線検証(VertexColorUv1.md §5)。Unlit で emissive = (color0.r, uv1.y, |uv1 の x 微分|)。
// 頂点カラー / UV1 を持たないメッシュでは既定値(白 / UV0 / UV0 の微分)が出る。
public struct GBufferTestVertexAttributesMaterial : IMaterial
{
    public typedef GBufferTestParams ParameterType;
    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public override bool isUnlit()
    {
        return true;
    }

    public MaterialSurface evalSurface(SurfaceContext ctx, GBufferTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 0.5;
        surface.metallic = 0.0;
        surface.emissive = float3(ctx.color0.r, ctx.uv1.y, abs(ctx.uv1Ddx.x) + abs(ctx.uv1Ddy.x));
        surface.alpha = 1.0;
        return surface;
    }
};

// オブジェクトの行列の結線検証(MaterialObjectContext.md O1)。Unlit で emissive = A⁻¹·(1,0,0) + 原点のワールド位置 + 4
// (G-Buffer は負を 0 に切るので 4 を足す)。行列の転置・平行移動の取り違えで値が変わる。
public struct GBufferTestObjectContextMaterial : IMaterial
{
    public typedef GBufferTestParams ParameterType;
    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public override bool isUnlit()
    {
        return true;
    }

    public MaterialSurface evalSurface(SurfaceContext ctx, GBufferTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 0.5;
        surface.metallic = 0.0;
        surface.emissive = WorldToObjectVector(ctx.localToWorld, float3(1.0, 0.0, 0.0))
            + ObjectPositionFromLocalToWorld(ctx.localToWorld) + float3(4.0, 4.0, 4.0);
        surface.alpha = 1.0;
        return surface;
    }
};

// 範囲・乱数・露出の結線検証(MaterialObjectContext.md O2〜O4)。Unlit で emissive = (Extent.x + Center.z, 乱数, 露出)。
public struct GBufferTestObjectBoundsRandomMaterial : IMaterial
{
    public typedef GBufferTestParams ParameterType;
    public static const bool usesVertexStage = false;
    public static const bool usesAlphaTest = false;

    public override bool isUnlit()
    {
        return true;
    }

    public MaterialSurface evalSurface(SurfaceContext ctx, GBufferTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 0.5;
        surface.metallic = 0.0;
        surface.emissive = float3(ctx.objectBoundsExtent.x + ctx.objectBoundsCenter.z, ctx.instanceRandom, ctx.exposure);
        surface.alpha = 1.0;
        return surface;
    }
};

// 頂点段(VertexContext)の行列の結線検証(MaterialObjectContext.md O1)。ワールドで +Z へ 0.25 ずらす変位を
// オブジェクト空間へ戻して返す(Transform Vector の World → Object を Position Offset へ)。Unlit で emissive.z = 画素のワールド Z。
// 頂点段の行列が単位行列のままだと、オブジェクト空間の 0.25 がスケールされてずれ量が変わる。
// 頂点段はマテリアルバッファからパラメータを読むので、描くときは MaterialSystem をつなぐ。
public struct GBufferTestObjectOffsetMaterial : IMaterial
{
    public typedef GBufferTestParams ParameterType;
    public static const bool usesVertexStage = true;
    public static const bool usesAlphaTest = false;

    public override bool isUnlit()
    {
        return true;
    }

    public override VertexResult evalVertex(VertexContext ctx, GBufferTestParams params)
    {
        VertexResult result;
        result.positionOffsetOS = WorldToObjectVector(ctx.localToWorld, float3(0.0, 0.0, 0.25));
        return result;
    }

    public MaterialSurface evalSurface(SurfaceContext ctx, GBufferTestParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(0.5, 0.5, 0.5);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 0.5;
        surface.metallic = 0.0;
        surface.emissive = float3(0.0, 0.0, ctx.positionWS.z);
        surface.alpha = 1.0;
        return surface;
    }
};
