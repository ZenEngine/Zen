module "ZnShaders.Scene.ZenMaterial";

// bindless サンプル用の静的サンプラ(RhiTests/Shaders/Sampling.slang と同じヒープスロット規約)。
SamplerState gLinearClamp : register(s2);
SamplerState gLinearWrap : register(s3);
SamplerState gLinearMirror : register(s7);

// パラメータブロックのテクスチャ欄は「bindless SRV index(下位 30bit)+ アドレスモード(上位 2bit。
// 0=Wrap/1=Clamp/2=Mirror)」のパック(MaterialBindingCache が bind 時に解決して書く)。生成 Slang には
// モードが現れない = SourceHash/PSO 不変。素の SRV index(既定マテリアル経路等)は上位 bit が 0 なので
// mode 0=Wrap に復号され従来挙動のまま。未解決(0xFFFFFFFF)は mode 3 + srv 0x3FFFFFFF に復号されるが、
// 従来の 0xFFFFFFFF 直サンプルと同じ「範囲外 index の未定義サンプル」であり挙動クラスは変わらない
// (既定マテリアルは呼ぶ前に 0xFFFFFFFF をガード済み。生成マテリアルは従来からガード無し)。
// サンプラ選択は**サンプル呼び出しごとの分岐**で書く(SamplerState を関数戻り値で動的選択すると
// DXC が "local resource not guaranteed to map to unique global resource" で拒否するため)。

// bindless SRV index を Texture2D として解決し、パックされたアドレスモードでサンプルする。
// 生成マテリアルの Texture Sample ノードのうち **UV をグラフで加工したもの**はここへ落ちる
// (暗黙のスクリーン微分。ラスタ経路では正確・VisBuffer リゾルブでは三角形境界の近似=既知の残課題。
// 加工 UV の厳密化はノードの解析的微分か SampleLevel 強制が要る — REAC 2025 Capcom スライド 35 と同じ tier 分け)。
public float4 sampleBindless2D(uint index, float2 uv)
{
    uint srv = index & 0x3FFFFFFFu;
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srv;
    Texture2D<float4> texture = handle;
    switch (index >> 30)
    {
    case 1: return texture.Sample(gLinearClamp, uv);
    case 2: return texture.Sample(gLinearMirror, uv);
    default: return texture.Sample(gLinearWrap, uv); // 0=Wrap(既定)。3 は未定義 → Wrap へ縮退
    }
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
    uint srv = index & 0x3FFFFFFFu;
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srv;
    Texture2D<float4> texture = handle;
    switch (index >> 30)
    {
    case 1: return texture.SampleGrad(gLinearClamp, ctx.uv0, ctx.uv0Ddx, ctx.uv0Ddy);
    case 2: return texture.SampleGrad(gLinearMirror, ctx.uv0, ctx.uv0Ddx, ctx.uv0Ddy);
    default: return texture.SampleGrad(gLinearWrap, ctx.uv0, ctx.uv0Ddx, ctx.uv0Ddy);
    }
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

    // アルファテスト判定(true = 描く)。discard は evalSurface に焼かず、消費テンプレート側が
    // `usesAlphaTest` でゲートして呼ぶ(discard 不可のステージ = メッシュ/コンピュートでも値として
    // 使えるようにするため)。Masked の生成マテリアルだけが実装を上書きする。
    bool alphaTestPasses(SurfaceContext ctx, ParameterType params)
    {
        return true;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, ParameterType params);
}
