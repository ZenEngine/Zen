module "ZnShaders.Scene.ZenMaterial";

import ZnShaders.Core.Normal; // UnpackNormalMap(BC5 対応の z 再構成を 1 箇所に集約)
import ZnShaders.Core.Sampling; // PcgHash(Per-Instance Random)
import ZnShaders.Scene.TextureStreaming; // 常駐下限 mip 表(サンプルのクランプ)

// bindless サンプル用の静的サンプラ(RhiTests/Shaders/Sampling.slang と同じヒープスロット規約)。
// GlobalRootSignature の静的サンプラの**単一宣言**。本モジュールを import する側は再宣言せずこれを使う
// (同じ register を別名で二重宣言すると E39001 binding overlap 警告になる)。
public SamplerState gLinearClamp : register(s2);
public SamplerState gLinearWrap : register(s3);
public SamplerState gAnisoClamp : register(s4); // 異方性 16×(マテリアルの既定は動的サンプラ。静的はテストや固定用途)
public SamplerState gLinearMirror : register(s7);

// パラメータブロックのテクスチャ欄は「bindless SRV index(下位 24bit)+ bindless サンプラ index(上位 8bit)」
// のパック(ZnRenderer/MaterialTextureRef.h。MaterialBindingCache が bind 時にアドレスモード+フィルタ設定から
// SamplerCache の動的サンプラを解決して書く)。生成 Slang にはサンプラが現れない = SourceHash/PSO 不変。
// 素の SRV index(既定マテリアル経路等)は上位 8bit が 0 = サンプラ 0 に復号され、SamplerCache が index 0 を
// **常に LinearWrap** にしているので従来挙動のまま。欄は常に有効な参照: 未指定・読み込み中・未解決は
// MaterialBindingCache が役割に応じた既定テクスチャ(1x1 の灰 / 平らな法線 / 欠落のマゼンタ)を結線する
// (0xFFFFFFFF を渡すと範囲外の bindless 参照 = 未定義動作。GPU-based validation の未初期化ディスクリプタ)。
static const uint kMaterialTextureSrvMask = 0x00FFFFFFu;
static const uint kMaterialTextureSamplerShift = 24u;

// パラメータブロック由来の参照は wave 内で一様とは限らない: VisBuffer リゾルブは同じバケット(= 同じシェーダ)の
// quad ごとに別のマテリアルインスタンス(= 別テクスチャ)を読み、マスク付きラスタの PS も wave に複数プリミティブが
// 混ざる。なので参照を解決する 3 関数は常に nonuniform を付ける(一様な値に付けても結果は同じ。付け忘れは未定義動作)。

// パック済みテクスチャ参照からサンプラを引く(SamplerDescriptorHeap の動的 index)。
SamplerState materialSampler(uint packedRef)
{
    DescriptorHandle<SamplerState> handle = (DescriptorHandle<SamplerState>)(packedRef >> kMaterialTextureSamplerShift);
    return nonuniform(handle);
}

Texture2D<float4> materialTexture2D(uint packedRef)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)(packedRef & kMaterialTextureSrvMask);
    return nonuniform(handle);
}

TextureCube<float4> materialTextureCube(uint packedRef)
{
    DescriptorHandle<TextureCube<float4>> handle = (DescriptorHandle<TextureCube<float4>>)(packedRef & kMaterialTextureSrvMask);
    return nonuniform(handle);
}

// キューブ欄(TextureCube Sample ノード)。方向(正規化しなくてよい)で引く。キューブは全 mip 常駐(ストリーミングしない)
// なので mip のクランプは通さない。欄が 2D の既定に落ちることは無い(ランタイムはキューブ欄にキューブの既定を結線する)。
// 表面の評価は暗黙のスクリーン微分(Texture Sample の加工 UV と同じ扱い)。
public float4 sampleBindlessCube(uint index, float3 direction)
{
    return materialTextureCube(index).Sample(materialSampler(index), direction);
}

// 頂点段(スクリーン微分が無い)は mip 0。
public float4 sampleBindlessCubeLevel0(uint index, float3 direction)
{
    return materialTextureCube(index).SampleLevel(materialSampler(index), direction, 0.0);
}

// テクスチャストリーミング: 常駐している最も細かい mip でサンプルをクランプする(未マップの mip = 読み出し 0 を
// サンプラに選ばせない)。表は ZnShaders.Scene.TextureStreaming(ストリーミング対象外は 0 = クランプなし)。
// 影の Masked の切り抜き(VisBufferMaskPixelStage が影の印で立てる。ShadowCache.md §14.2 の (b)): mip tail より細かい mip を読まない
// = 影がテクスチャのストリーミングに左右されない(影のキャッシュは mip の変化で描き直さなくてよい)。主ビューでは常に false。
public static bool gMaterialClampToTailMip = false;

public float materialTextureMinMip(uint packedRef)
{
    const uint srv = packedRef & kMaterialTextureSrvMask;
    const float resident = LoadTextureMinMip(srv);
    return gMaterialClampToTailMip ? max(resident, LoadTextureTailMip(srv)) : resident;
}

// Material Parameter Collection の参照欄(ZnRenderer/MaterialCollectionBuffer.h のパック: 下位 20bit = コレクション
// バッファの bindless raw SRV index / 上位 12bit = float4 レジスタ index)。生成マテリアルの Collection Parameter
// ノードはここへ落ちる。未解決(0xFFFFFFFF = コレクション未ロード/パラメータ名不明)は 0 を返す
// (テクスチャと違い黙って範囲外を読まない = 値の欠落は「0」として決定的)。
static const uint kMaterialCollectionSrvMask = 0x000FFFFFu;
static const uint kMaterialCollectionRegisterShift = 20u;

public float4 loadCollectionParameter(uint packedRef)
{
    if (packedRef == 0xFFFFFFFFu)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)(packedRef & kMaterialCollectionSrvMask);
    ByteAddressBuffer registers = nonuniform(handle);
    return registers.Load<float4>((packedRef >> kMaterialCollectionRegisterShift) * 16u);
}

// bindless SRV index を Texture2D として解決し、パックされたサンプラでサンプルする。
// 生成マテリアルの Texture Sample ノードのうち **UV をグラフで加工したもの**はここへ落ちる
// (暗黙のスクリーン微分。ラスタ経路では正確・VisBuffer リゾルブでは三角形境界の近似=既知の残課題。
// 加工 UV の厳密化はノードの解析的微分か SampleLevel 強制が要る — REAC 2025 Capcom スライド 35 と同じ tier 分け)。
public float4 sampleBindless2D(uint index, float2 uv)
{
    return materialTexture2D(index).Sample(materialSampler(index), uv, int2(0, 0), materialTextureMinMip(index));
}

// **任意 UV + 明示勾配で SampleGrad する版**。UV を positionWS 等から作るマテリアル(地形のワールド XZ
// タイリング)向け。勾配は呼び出し側が ctx.positionDdxWS/DdyWS 等の解析的微分から作る(暗黙 ddx/ddy は
// VisBuffer リゾルブの三角形境界で隣三角形の復元値が混ざりミップ選択が破綻する)。
public float4 sampleBindless2DGrad(uint index, float2 uv, float2 uvDdx, float2 uvDdy)
{
    return materialTexture2D(index).SampleGrad(materialSampler(index), uv, uvDdx, uvDdy, int2(0, 0), materialTextureMinMip(index));
}

// **任意 mip を明示する SampleLevel 版**。スクリーン微分の無いコンピュート(地形の地表合成)向け。
public float4 sampleBindless2DLevel(uint index, float2 uv, float level)
{
    return materialTexture2D(index).SampleLevel(materialSampler(index), uv, max(level, materialTextureMinMip(index)));
}

public struct VertexContext
{
    public float3 positionOS;
    public float3 normalOS;
    public float2 uv0;
    public float time;
    // オブジェクト → ワールド(アフィン。行 = 出力の x/y/z、列 3 = 平行移動)。Object Position / Transform ノード
    // (Docs/Design/MaterialObjectContext.md)。持たない経路は単位行列(IdentityLocalToWorld)。
    public float3x4 localToWorld;
    // Object Bounds(メッシュのローカル AABB。未変形・LOD に依らない)と Per-Instance Random(0〜1)。O2 / O3。
    public float3 objectBoundsCenter;
    public float3 objectBoundsExtent;
    public float instanceRandom;
};

/** 種(32bit)→ インスタンスごとの乱数 [0, 1)(Per-Instance Random。ラスタと VisBuffer で同じ式)。 */
public float InstanceRandomFromSeed(uint seed)
{
    return float(PcgHash(seed) >> 8) * (1.0 / 16777216.0);
}

/** オブジェクト → ワールドの単位行列(オブジェクトを持たない経路: 粒子・RT の焼き・VisBuffer マスク)。 */
public float3x4 IdentityLocalToWorld()
{
    return float3x4(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0);
}

/** 4×4 のモデル行列(列ベクトル規約。上 3 行がアフィン)からオブジェクト → ワールドを取る。 */
public float3x4 LocalToWorldFromModel(float4x4 model)
{
    return float3x4(model[0], model[1], model[2]);
}

/** オブジェクトの原点のワールド位置(= 行列の平行移動の列)。 */
public float3 ObjectPositionFromLocalToWorld(float3x4 localToWorld)
{
    return float3(localToWorld[0].w, localToWorld[1].w, localToWorld[2].w);
}

/** オブジェクト空間の方向 → ワールド(3×3 部分。正規化しない)。 */
public float3 ObjectToWorldVector(float3x4 localToWorld, float3 v)
{
    return mul((float3x3)localToWorld, v);
}

/** オブジェクト空間の位置 → ワールド。 */
public float3 ObjectToWorldPosition(float3x4 localToWorld, float3 p)
{
    return mul(localToWorld, float4(p, 1.0));
}

/**
* 3×3 部分の逆行列(余因子の転置 ÷ 行列式)。特異の判定は「行列式 ÷ 3 列の長さの積」(向き・一様スケールに依らない無次元の量)で行い、
* ほぼ特異(1e-6 未満)なら 0 行列を返す(ゼロスケール等。Docs/Design/MaterialObjectContext.md §3)。
*/
public float3x3 InverseLinear(float3x4 localToWorld)
{
    const float3x3 m = (float3x3)localToWorld;
    const float3 c0 = float3(m[0][0], m[1][0], m[2][0]);
    const float3 c1 = float3(m[0][1], m[1][1], m[2][1]);
    const float3 c2 = float3(m[0][2], m[1][2], m[2][2]);
    const float3 r0 = cross(c1, c2);
    const float3 r1 = cross(c2, c0);
    const float3 r2 = cross(c0, c1);
    const float det = dot(c0, r0);
    const float scale = length(c0) * length(c1) * length(c2);
    if (!(abs(det) > 1.0e-6 * scale) || scale <= 0.0)
    {
        return float3x3(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    }
    // 逆行列の行 i = (列 j, 列 k の外積) / det(行列の列ベクトルとの内積が 1 になる)。
    return float3x3(r0, r1, r2) / det;
}

/** ワールドの方向 → オブジェクト空間(一般の逆。正規化しない)。 */
public float3 WorldToObjectVector(float3x4 localToWorld, float3 v)
{
    return mul(InverseLinear(localToWorld), v);
}

/** ワールドの位置 → オブジェクト空間(A⁻¹(p − t))。 */
public float3 WorldToObjectPosition(float3x4 localToWorld, float3 p)
{
    return mul(InverseLinear(localToWorld), p - ObjectPositionFromLocalToWorld(localToWorld));
}

// **頂点ステージ用のサンプル**(SampleLevel 固定 mip)。VS には スクリーン微分が存在しないため、
// 生成マテリアルの evalVertex 内の Texture Sample ノードは全てここへ落ちる(mip 0 固定)。
public float4 sampleBindless2DLevel0(uint index, float2 uv)
{
    return materialTexture2D(index).SampleLevel(materialSampler(index), uv, materialTextureMinMip(index));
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
    // 頂点カラー(COLOR_0。リニア RGBA)と第 2 UV(+ スクリーン微分。uv0 と同じ規約)。持たないメッシュ・経路は
    // 既定値(色 = 白 / uv1 = uv0)= SetDefaultVertexAttributes。VertexColorUv1.md §3.2。
    public float4 color0;
    public float2 uv1;
    public float2 uv1Ddx;
    public float2 uv1Ddy;
    // オブジェクト → ワールド(アフィン)。Object Position / Transform ノード(Docs/Design/MaterialObjectContext.md)。
    // ラスタ = push 定数のモデル行列、VisBuffer リゾルブ = インスタンス記録の列、水 = push 定数、オブジェクトを持たない経路は単位行列。
    public float3x4 localToWorld;
    // Object Bounds(メッシュのローカル AABB の中心と半分の大きさ。未変形)/ Per-Instance Random(0〜1)/ Exposure(画面の露出。
    // 前フレームの確定値 = 今のフレームの自動露出はマテリアルの結果から求めるため)。O2〜O4。持たない経路は 0 / 0 / 1。
    public float3 objectBoundsCenter;
    public float3 objectBoundsExtent;
    public float instanceRandom;
    public float exposure;
};

/** オブジェクト・ビューの文脈を持たない経路の中立値(RT の焼き・VisBuffer マスク)。 */
public void SetNeutralObjectContext(inout SurfaceContext ctx)
{
    ctx.localToWorld = IdentityLocalToWorld();
    ctx.objectBoundsCenter = float3(0.0, 0.0, 0.0);
    ctx.objectBoundsExtent = float3(0.0, 0.0, 0.0);
    ctx.instanceRandom = 0.0;
    ctx.exposure = 1.0;
}

/** 頂点カラー / UV1 を持たない経路の既定値(uv0 / uv0Ddx / uv0Ddy を先に埋めてから呼ぶ)。 */
public void SetDefaultVertexAttributes(inout SurfaceContext ctx)
{
    ctx.color0 = float4(1.0, 1.0, 1.0, 1.0);
    ctx.uv1 = ctx.uv0;
    ctx.uv1Ddx = ctx.uv0Ddx;
    ctx.uv1Ddy = ctx.uv0Ddy;
}

// **解析的勾配で SampleGrad する版**(UV = 素の ctx.uv0)。生成マテリアルの Texture Sample ノードは
// UV 未接続(= uv0 直結)のときこちらへ落ちる(SlangMaterialCompiler)。既定マテリアルのアルベドも同様。
// VisBuffer リゾルブでも三角形境界でミップ選択が破綻しない。
public float4 sampleBindless2D(SurfaceContext ctx, uint index)
{
    return materialTexture2D(index).SampleGrad(materialSampler(index), ctx.uv0, ctx.uv0Ddx, ctx.uv0Ddy, int2(0, 0),
        materialTextureMinMip(index));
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
public struct TangentFrame
{
    public float3 tangent;
    public float3 bitangent;
    public float3 normal;
};

// 接線フレーム(法線マップと Transform Vector の World ⇔ Tangent が共有)。主経路 = MikkTSpace 頂点接線を法線と直交化、
// フォールバック = cotangent frame(正規直交ではない = 最大の軸で正規化)。UV 退化は tangent / bitangent = 0。
public TangentFrame BuildTangentFrame(SurfaceContext ctx)
{
    TangentFrame frame;
    const float3 n = normalize(ctx.normalWS);
    frame.normal = n;
    if (ctx.tangentWS.w != 0.0)
    {
        // MikkTSpace 頂点接線: 補間後に法線と直交化(Gram-Schmidt)し、bitangent は handedness から再構成
        // (MikkTSpace の規約 = B は保存せず sign · cross(N, T) で作る。ベイカーと同じ復元式)。
        float3 tangent = ctx.tangentWS.xyz - n * dot(n, ctx.tangentWS.xyz);
        const float tangentLenSq = dot(tangent, tangent);
        if (tangentLenSq > 1e-16)
        {
            tangent *= rsqrt(tangentLenSq);
            frame.tangent = tangent;
            frame.bitangent = ctx.tangentWS.w * cross(n, tangent);
            return frame;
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
        frame.tangent = float3(0.0, 0.0, 0.0); // UV 退化(微分ゼロ)= 摂動なし
        frame.bitangent = float3(0.0, 0.0, 0.0);
        return frame;
    }
    const float invMax = rsqrt(maxLenSq);
    frame.tangent = tangent * invMax;
    frame.bitangent = bitangent * invMax;
    return frame;
}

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
    const TangentFrame frame = BuildTangentFrame(ctx);
    // world = T*x + B*y + N*z(明示式。mul の行列規約に依存しない)。UV 退化は T = B = 0 = 摂動なし。
    return normalize(frame.tangent * normalTS.x + frame.bitangent * normalTS.y + frame.normal * normalTS.z);
}

// ワールドのベクトル → 接線空間(x = 接線 / y = 従接線 / z = 法線への射影。正規化しない)。MikkTSpace の正規直交フレームでは
// 厳密な逆。cotangent のフォールバック(正規直交でない)では近似。Transform Vector の World → Tangent(室内のキューブマップなど)。
public float3 WorldToTangentVector(SurfaceContext ctx, float3 v)
{
    const TangentFrame frame = BuildTangentFrame(ctx);
    return float3(dot(v, frame.tangent), dot(v, frame.bitangent), dot(v, frame.normal));
}

// 接線空間のベクトル → ワールド(T*x + B*y + N*z。正規化しない)。
public float3 TangentToWorldVector(SurfaceContext ctx, float3 v)
{
    const TangentFrame frame = BuildTangentFrame(ctx);
    return frame.tangent * v.x + frame.bitangent * v.y + frame.normal * v.z;
}

// ---- パーティクル(エフェクト)の粒情報(Docs/Design/EffectSystem.md §3-2) ----
// マテリアルグラフの **Particle Color ノード**の lower 先。エフェクトの粒用ピクセル段
// (ZnShaders.Effects.EffectParticleMaterial)が evalSurface の前に粒の色を詰める。それ以外の段(メッシュの
// forward / G-Buffer など)では既定値の白のまま = 同じマテリアルをメッシュに貼っても色は変わらない。
// 色は露出で割り戻した値(粒の色は表示基準 = 0.5 はシーンの明るさに依らず 0.5 に見える。組み込みスプライトと同じ)。
public struct ParticleInfo
{
    public float4 color; // rgb = 粒の色(露出で割り戻し済み)、a = 粒の不透明度
};

static float4 gZnParticleColor = float4(1.0, 1.0, 1.0, 1.0);

/** Particle Color ノードの lower 先。 */
public ParticleInfo GetParticleInfo()
{
    ParticleInfo info;
    info.color = gZnParticleColor;
    return info;
}

/** 粒用ピクセル段が evalSurface の前に呼ぶ。 */
public void SetParticleColor(float4 color)
{
    gZnParticleColor = color;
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

    // サブサーフェスの強さ(Shading Model = SubsurfaceProfile の Subsurface Scale ピン。SubsurfaceScattering.md §8.4)。
    // 0..1、既定 1 = 肌。0 = その画素は既定のシェーディングモデルと同じ結果(ぼかしの半径・二層鏡面・透過が 0 へ寄る)。
    // ピンを使う生成マテリアルだけが上書きする(既定は定数 1 に畳まれる)。evalSubsurfaceThickness が負(非対応)なら使われない。
    float evalSubsurfaceScale(SurfaceContext ctx, ParameterType params)
    {
        return 1.0;
    }

    // サブサーフェスのプロファイルの枠番号(シーンごとの表の枠。0..255。SubsurfaceScattering.md §8.1)。
    // 0 = 既定のプロファイル(r.SSS.*)。Shading Model = SubsurfaceProfile の生成マテリアルだけが上書きし、
    // パラメータブロックの枠番号の欄(ランタイムが結線時に書く)を返す。evalSubsurfaceThickness が負(非対応)なら使われない。
    float evalSubsurfaceProfile(SurfaceContext ctx, ParameterType params)
    {
        return 0.0;
    }

    // 植生シェーディングモデル(Foliage.md M1)。負 = 非対応。0..1 = 葉の透過量(Translucency Amount)。
    // 消費テンプレートは G-Buffer0 alpha の [0.5, 0.75] 帯へ符号化し(ZnShaders.Shading.Foliage)、
    // ライティングが背面光の透過項を足す。Shading Model = Foliage の生成マテリアルだけが上書きする。
    float evalFoliageTranslucency(SurfaceContext ctx, ParameterType params)
    {
        return -1.0;
    }

    // クリアコートシェーディングモデル(Docs/Design/ClearCoat.md)。x < 0 = 非対応。
    // x = コートの量 0..1(被覆・マスク)/ y = コートの粗さ 0..1(下地の Roughness とは独立)。
    // 消費テンプレートは G-Buffer0 alpha = 192/255 の印と G-Buffer2 の b/a へ符号化し(ZnShaders.Shading.ClearCoat)、
    // ライティングが F0 = 0.04 の 2 つ目の GGX ローブを重ね、下地を (1 - Fc) で減衰する。
    // Shading Model = Clear Coat の生成マテリアルだけが上書きする。
    float2 evalClearCoat(SurfaceContext ctx, ParameterType params)
    {
        return float2(-1.0, 0.0);
    }

    // マテリアル AO(Ambient Occlusion ピン。Docs/Design/GBufferEmissiveAoUnlit.md)。0..1、既定 1 = 遮蔽なし。
    // 消費テンプレートは G-Buffer3 の a へ書き、ライティングが SSAO と min で合成して環境光にだけ掛ける。
    // ピンを使う生成マテリアル(と AO を計算する組み込みマテリアル)だけが上書きする(既定は定数 1 に畳まれる)。
    float evalAmbientOcclusion(SurfaceContext ctx, ParameterType params)
    {
        return 1.0;
    }

    // Unlit シェーディングモデル(GBufferEmissiveAoUnlit.md)。true = ライティングを全部飛ばし、evalSurface の emissive を
    // そのまま出す(Unlit の色 = Emissive ピン)。消費テンプレートは G-Buffer0 alpha = 224/255 の印と G-Buffer3 の rgb へ符号化する。
    // Shading Model = Unlit の生成マテリアルだけが上書きする。
    bool isUnlit()
    {
        return false;
    }

    // 幾何スペキュラ AA(ZnShaders.Shading.SpecularAa)を掛けるか。既定 false = マテリアルの粗さのまま(RenderPipeline.md §2-1-b)。
    // 細い三角形・輪郭・法線の折れ目で粗さを過大に見積もり滑らかな金属の縁が光るので、出力ノードの Specular Anti-Aliasing を
    // On にした生成マテリアルだけが上書きする。水面(WaterMaterial)はこれを見ず常に掛ける。
    bool usesSpecularAntiAliasing()
    {
        return false;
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
