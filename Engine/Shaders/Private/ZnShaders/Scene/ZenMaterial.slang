module "ZnShaders.Scene.ZenMaterial";

// bindless サンプル用の静的サンプラ(RhiTests/Shaders/Sampling.slang と同じヒープスロット規約)。
SamplerState gLinearWrap : register(s3);

// bindless SRV index を Texture2D として解決し、LinearWrap でサンプルする。
// 生成マテリアルの Texture Sample ノードのうち **UV をグラフで加工したもの**はここへ落ちる
// (暗黙のスクリーン微分。ラスタ経路では正確・VisBuffer リゾルブでは三角形境界の近似=既知の残課題。
// 加工 UV の厳密化はノードの解析的微分か SampleLevel 強制が要る — REAC 2025 Capcom スライド 35 と同じ tier 分け)。
public float4 sampleBindless2D(uint index, float2 uv)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)index;
    Texture2D<float4> texture = handle;
    return texture.Sample(gLinearWrap, uv);
}

public struct VertexContext
{
    public float3 positionOS;
    public float3 normalOS;
    public float2 uv0;
    public float time;
};

public struct SurfaceContext
{
    public float3 positionWS;
    public float3 normalWS;
    public float2 uv0;
    public float3 viewDirWS;
    // uv0 / positionWS の **スクリーン微分(1px あたり)**。ラスタ経路は ddx/ddy(真のインターポラント
    // = 正確)、VisBuffer リゾルブは**バリセントリックの解析的微分**で充填する。復元値への暗黙 ddx/ddy は
    // 三角形境界の quad で隣三角形の値が混ざり、ミップ選択(シマー/ボケ)と cotangent frame が壊れる。
    // 出典: [Hable 2021] "Visibility Buffer Rendering with Material Graphs" / REAC 2025 Capcom
    // スライド 35(シェーダグラフは解析的微分・困難ケースは SampleLevel 強制)。
    public float2 uv0Ddx;
    public float2 uv0Ddy;
    public float3 positionDdxWS;
    public float3 positionDdyWS;
};

// **解析的勾配で SampleGrad する版**(UV = 素の ctx.uv0)。生成マテリアルの Texture Sample ノードは
// UV 未接続(= uv0 直結)のときこちらへ落ちる(SlangMaterialCompiler)。既定マテリアルのアルベドも同様。
// VisBuffer リゾルブでも三角形境界でミップ選択が破綻しない。
public float4 sampleBindless2D(SurfaceContext ctx, uint index)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)index;
    Texture2D<float4> texture = handle;
    return texture.SampleGrad(gLinearWrap, ctx.uv0, ctx.uv0Ddx, ctx.uv0Ddy);
}

public struct VertexResult
{
    public float3 positionOffsetOS;
};

public struct MaterialSurface
{
    public float3 baseColor;
    public float3 normalWS;
    public float roughness;
    public float metallic;
    public float3 emissive;
    public float alpha;
};

// スクリーン微分から接空間基底(cotangent frame)を作り、ノーマルマップの法線をワールドへ変換する。
// 頂点フォーマットにタンジェントが無い(pos/normal/uv の 32B)ため、微分から導出する(Mikkelsen 流。
// 出典: [Schüler 2007/2013] "Normal Mapping without Precomputed Tangents" の cotangent frame)。
// 微分は **ctx の解析的スクリーン微分**を使う(暗黙 ddx/ddy だと VisBuffer リゾルブの三角形境界で
// 隣三角形の復元値が混ざり接空間が壊れる。ラスタ経路は充填側が ddx/ddy を入れる=従来と同値)。
// encodedNormalTS は**テクスチャ符号化([0,1])**のタンジェント空間法線(サンプル値をそのまま渡す)。
public float3 PerturbNormalFromMap(SurfaceContext ctx, float3 encodedNormalTS)
{
    // Z はサンプルの B ではなく XY から再構成する(BC5=RG 2ch のノーマルにも対応。単位半球 +Z 前提)。
    const float2 nxy = encodedNormalTS.xy * 2.0 - 1.0;
    const float3 normalTS = float3(nxy, sqrt(saturate(1.0 - dot(nxy, nxy))));
    const float3 n = normalize(ctx.normalWS);
    const float3 dp1 = ctx.positionDdxWS;
    const float3 dp2 = ctx.positionDdyWS;
    const float2 duv1 = ctx.uv0Ddx;
    const float2 duv2 = ctx.uv0Ddy;
    const float3 dp2perp = cross(dp2, n);
    const float3 dp1perp = cross(n, dp1);
    float3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 bitangent = dp2perp * duv1.y + dp1perp * duv2.y;
    const float maxLenSq = max(dot(tangent, tangent), dot(bitangent, bitangent));
    if (maxLenSq <= 1e-20)
    {
        return n; // UV 退化(微分ゼロ)は摂動なし
    }
    const float invMax = rsqrt(maxLenSq);
    tangent *= invMax;
    bitangent *= invMax;
    // world = T*x + B*y + N*z(明示式。mul の行列規約に依存しない)
    return normalize(tangent * normalTS.x + bitangent * normalTS.y + n * normalTS.z);
}

public interface IMaterial
{
    associatedtype ParameterType;

    static const bool usesVertexStage;
    static const bool usesAlphaTest;

    VertexResult evalVertex(VertexContext ctx, ParameterType params)
    {
        VertexResult r;
        r.positionOffsetOS = 0.0;
        return r;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, ParameterType params);
}
