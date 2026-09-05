module "ZnShaders.Scene.ZenMaterial";

import ZnShaders.Core.Normal; // UnpackNormalMap(BC5 対応の z 再構成を 1 箇所に集約)

// bindless サンプル用の静的サンプラ(RhiTests/Shaders/Sampling.slang と同じヒープスロット規約)。
// GlobalRootSignature の静的サンプラの**単一宣言**。本モジュールを import する側は再宣言せずこれを使う
// (同じ register を別名で二重宣言すると E39001 binding overlap 警告になる)。
public SamplerState gLinearClamp : register(s2);
public SamplerState gLinearWrap : register(s3);
public SamplerState gLinearMirror : register(s7);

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

// **任意 UV + 明示勾配で SampleGrad する版**。UV を positionWS 等から作るマテリアル(地形のワールド XZ
// タイリング)向け。勾配は呼び出し側が ctx.positionDdxWS/DdyWS 等の解析的微分から作る(暗黙 ddx/ddy は
// VisBuffer リゾルブの三角形境界で隣三角形の復元値が混ざりミップ選択が破綻する)。
public float4 sampleBindless2DGrad(uint index, float2 uv, float2 uvDdx, float2 uvDdy)
{
    uint srv = index & 0x3FFFFFFFu;
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srv;
    Texture2D<float4> texture = handle;
    switch (index >> 30)
    {
    case 1: return texture.SampleGrad(gLinearClamp, uv, uvDdx, uvDdy);
    case 2: return texture.SampleGrad(gLinearMirror, uv, uvDdx, uvDdy);
    default: return texture.SampleGrad(gLinearWrap, uv, uvDdx, uvDdy);
    }
}

public struct VertexContext
{
    public float3 positionOS;
    public float3 normalOS;
    public float2 uv0;
    public float time;
};

// **頂点ステージ用のサンプル**(SampleLevel 固定 mip)。VS には スクリーン微分が存在しないため、
// 生成マテリアルの evalVertex 内の Texture Sample ノードは全てここへ落ちる(mip 0 固定)。
public float4 sampleBindless2DLevel0(uint index, float2 uv)
{
    uint srv = index & 0x3FFFFFFFu;
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srv;
    Texture2D<float4> texture = handle;
    switch (index >> 30)
    {
    case 1: return texture.SampleLevel(gLinearClamp, uv, 0.0);
    case 2: return texture.SampleLevel(gLinearMirror, uv, 0.0);
    default: return texture.SampleLevel(gLinearWrap, uv, 0.0);
    }
}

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
    // 経過時間 秒(Time ノード)。ラスタ/シャドウ経路は push 定数(MeshPushConstants.gTimeSeconds)、
    // VisBuffer 経路はパス定数(ラスタ MS → primitive / リゾルブ cbuffer)から充填する。
    // シャドウの b1 は GPU フィット時にフィットバッファ直指し(viewProj 以外読めない)なので per-view には置かない。
    public float time;
    // MikkTSpace 接線(ワールド空間・補間済み)。w = handedness(±1。bitangent = w · cross(N, T))。
    // **w == 0 = 接線なし**(UV 無しメッシュ/スキンド/接線を持たない充填元)で、PerturbNormalFromMap は
    // スクリーン微分の cotangent frame へフォールバックする。充填はラスタ VS インターポラント/
    // VisBuffer リゾルブのバリセントリック補間(頂点フォーマットの MikkTSpace 接線が源)。
    public float4 tangentWS;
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

// ノーマルマップの法線をタンジェント空間からワールドへ変換する。
// **主経路 = 頂点の MikkTSpace 接線**(ctx.tangentWS。w = handedness)。ベイカー(Substance 等)と同一の
// 接空間 = synced workflow で、ベイク済みノーマルマップの補正成分が正しく打ち消される。
// **フォールバック = cotangent frame**(接線なし: UV 無しメッシュ/スキンド)。スクリーン微分から導出する
// (出典: [Schüler 2007/2013] "Normal Mapping without Precomputed Tangents")。
// 微分は **ctx の解析的スクリーン微分**を使う(暗黙 ddx/ddy だと VisBuffer リゾルブの三角形境界で
// 隣三角形の復元値が混ざり接空間が壊れる。ラスタ経路は充填側が ddx/ddy を入れる=従来と同値)。
// encodedNormalTS は**テクスチャ符号化([0,1])**のタンジェント空間法線(サンプル値をそのまま渡す)。
public float3 PerturbNormalFromMap(SurfaceContext ctx, float3 encodedNormalTS)
{
    // Z はサンプルの B ではなく XY から再構成する(BC5=RG 2ch のノーマルにも対応。単位半球 +Z 前提)。
    const float3 normalTS = UnpackNormalMap(encodedNormalTS.xy);
    const float3 n = normalize(ctx.normalWS);

    if (ctx.tangentWS.w != 0.0)
    {
        // MikkTSpace 頂点接線: 補間後に法線と直交化(Gram-Schmidt)し、bitangent は handedness から再構成
        // (MikkTSpace の規約 = B は保存せず sign · cross(N, T) で作る。ベイカーと同じ復元式)。
        float3 tangent = ctx.tangentWS.xyz - n * dot(n, ctx.tangentWS.xyz);
        const float tangentLenSq = dot(tangent, tangent);
        if (tangentLenSq > 1e-16)
        {
            tangent *= rsqrt(tangentLenSq);
            const float3 bitangent = ctx.tangentWS.w * cross(n, tangent);
            return normalize(tangent * normalTS.x + bitangent * normalTS.y + n * normalTS.z);
        }
    }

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

    // サブサーフェス(肌)シェーディングモデル。負 = 非対応(既定 = 通常の deferred ライティング)。
    // 0..1 = **追加**厚み(0 = シャドウマップ由来の幾何厚みのみ、1 = r.SSS.ThicknessCm ぶん厚い)。消費テンプレートは G-Buffer0 の alpha に符号化し
    // (ZnShaders.Shading.Subsurface)、ライティングが拡散を分離して SSS パスがぼかす。
    // Shading Model = Subsurface の生成マテリアルだけが実装を上書きする(既定は特殊化で定数 1.0 に畳まれる)。
    float evalSubsurfaceThickness(SurfaceContext ctx, ParameterType params)
    {
        return -1.0;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, ParameterType params);
}

// ---- SingleLayerWater(海洋の水マテリアル。Docs/Design/Ocean.md §2) ----
// evalSurface の解釈: baseColor = 散乱色(deep/インスキャッタ)/ roughness = 水面粗さ /
// normalWS = 摂動込み法線(ctx.normalWS には FFT の解析法線が入って渡る)/ emissive = 加算発光 /
// metallic・alpha は未使用。追加の水物性は evalWaterExtras が返す。
public struct WaterMaterialExtras
{
    public float3 absorption;        // Beer-Lambert 吸収係数(1/m。赤から死ぬ)
    public float refractionStrength; // 屈折の歪み量スケール(1 = 既定)
    public float sssStrength;        // 逆光の波頭透過スケール(1 = 既定)
    public float3 foamColor;         // 白波のアルベド
    public float foamRoughness;      // 白波の粗さ
    public float foamMask;           // 白波 coverage の乗数(1 = 既定。テクスチャで泡を削る/足す)
    public float specularScale;      // Fresnel F0(0.02)の乗数(1 = 既定)
    public float scatterIntensity;   // 散乱色(Base Color)の乗数(1 = 既定。深さで暗くする等)
};

// 水マテリアル(SingleLayerWater ドメインの生成マテリアルが実装)。ラスタ・屈折・ライティングの
// 骨格はエンジン側テンプレート(ZnShaders.Shading.WaterMaterial の OceanWaterPixelStage)が持ち、
// グラフ作者は水の物性だけを返す(UE の Single Layer Water と同じ割り切り)。
public interface IWaterMaterial : IMaterial
{
    WaterMaterialExtras evalWaterExtras(SurfaceContext ctx, ParameterType params);
}
