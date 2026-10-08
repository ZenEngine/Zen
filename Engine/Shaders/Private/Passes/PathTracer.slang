// リファレンス・パストレーサ(DXR インライン RayQuery・プログレッシブ蓄積)。
// ラスタパイプラインの検証基準として、同一のライト定義・マテリアルモデル(GGX+Lambert)・
// 減衰モデル(PointAttenuation/SpotConeAttenuation)で無バイアスのグラウンドトゥルースを描く。
//
//   CsPathTracer: 1 ピクセル 1 パス/フレーム。前フレームの平均へ逐次平均で蓄積する
//                 (蓄積リセットは C++ 側がカメラ移動/リサイズで判定)。
//
// 積分器:
//  - NEE(次イベント推定): 毎バウンスで全ライト(太陽/ポイント/スポット)から 1 灯を一様に選び
//    シャドウレイで直接光を推定。ポイント/スポットはデルタ光なので NEE が厳密(MIS 不要)。
//  - MIS: 太陽は角半径を持つ円錐光として扱い、NEE(円錐サンプル)と BSDF サンプルの両経路を
//    パワーヒューリスティックで合成(どちらか一方だけでは粗面/鏡面の一方が高分散になる)。
//  - 空: ミス時にスカイキューブ(SkyLightCapture の生放射輝度)を BSDF レイで取得(NEE は
//    空をサンプルしないため MIS 重みは常に 1)。太陽ディスクはキューブに含まれない(円錐光が担う)。
//  - BSDF サンプリング: cosine 拡散 + GGX VNDF スペキュラのローブ選択。評価はラスタと同じ
//    SpecularD/V/F + Lambert(DeferredLighting と同一の応答=参照比較が成立する)。
//  - ロシアンルーレット(3 バウンス以降)+ 任意のファイアフライ・クランプ(radianceClamp>0)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.RayTracing; // トレース(候補ループ + マスクのアルファテスト)とレイからのテクスチャ読み(正典)
import ZnShaders.Core.Math;
import ZnShaders.Core.Sampling; // SampleGgxVndf / SmithG1 / BuildOrthonormalBasis(正典)
import ZnShaders.Core.View;
import ZnShaders.Core.Color;
import ZnShaders.Shading.Brdf;
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Shading.Subsurface; // 肌のプロファイルの表(ランダムウォークの散乱係数の元)

// パス定数(b2)。C++ は生成ミラー(.g.h の gPathTracerCB)を充填し SetPassConstants で供給する。
struct PathTracerPassConstants
{
    uint tlasIndex;                   // TLAS の bindless SRV
    uint shadeTableIndex;             // ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;            // テーブル先頭バイトオフセット(トランジェント内)
    uint materialBufferIndex;         // 共有マテリアルパラメータバッファ(raw SRV)

    uint skyCubeIndex;                // スカイ放射輝度キューブ(ミス時の環境光。無効=黒)
    uint directionalLightBufferIndex; // GpuDirectionalLight 配列(先頭が太陽)
    uint directionalLightCount;
    uint pointLightBufferIndex;

    uint pointLightCount;
    uint spotLightBufferIndex;
    uint spotLightCount;
    uint prevIndex;                   // 前フレームの蓄積平均(historyValid=1 のとき読む)

    uint outputUavIndex;              // 蓄積出力(今フレームの平均)
    uint historyValid;                // 0 = 蓄積リセット(今フレームの放射輝度をそのまま書く)
    uint sampleIndex;                 // 蓄積済みサンプル数(このフレームが n+1 個目)
    uint maxBounces;                  // 最大バウンス数(1 = 直接光のみ)

    uint width;
    uint height;
    float radianceClamp;              // パス放射輝度の上限(0 = クランプなし=完全無バイアス)
    uint sssProfileBufferIndex;       // 肌のプロファイルの表(SubsurfaceProfileGpu × 256。無効 = 肌も拡散面)

    uint sssMaxSteps;                 // 肌のランダムウォークの散乱回数の上限(0 = 無効)
    uint pad0;
    uint pad1;
    uint pad2;
};
ConstantBuffer<PathTracerPassConstants> gPathTracer : register(b2);

// 静的サンプラ(GlobalRootSignature 規約): s2 = LinearClamp(スカイキューブ)、s3 = LinearWrap(アルベド)。
SamplerState gPtLinearClamp : register(s2);
SamplerState gPtLinearWrap : register(s3);

static const uint kInvalidIndex = 0xFFFFFFFF;
static const float kRayTMax = 100000.0;
static const float kRayOffset = 0.002;         // 自己交差回避の法線オフセット(m)
static const float kMinRoughness = 0.05;       // スペキュラローブの下限(デルタ化と D クランプ回避)
static const float kSunAngularRadius = 0.00465; // 太陽の角半径(rad。視直径 ~0.53°)

// ===== 乱数(PCG。シードの PcgHash は Core.Sampling)=====

float RandFloat(inout uint state)
{
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28) + 4u)) ^ state) * 277803737u;
    word = (word >> 22) ^ word;
    return float(word) * (1.0 / 4294967296.0);
}

float2 RandFloat2(inout uint state)
{
    const float x = RandFloat(state);
    const float y = RandFloat(state);
    return float2(x, y);
}

// ===== 幾何ユーティリティ =====
// 正規直交基底(BuildOrthonormalBasis)/ GGX VNDF(SampleGgxVndf/SmithG1)は
// ZnShaders.Core.Sampling(正典)を使う。

// cosine 半球サンプル(接空間 +Z 上)。pdf = cosθ/π。
float3 SampleCosineHemisphere(float2 u)
{
    const float r = sqrt(u.x);
    const float phi = TWO_PI * u.y;
    return float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u.x)));
}

// パワーヒューリスティック(β=2)。
float PowerHeuristic(float pdfA, float pdfB)
{
    const float a2 = pdfA * pdfA;
    return a2 / max(a2 + pdfB * pdfB, 1e-12);
}

// 円錐内の一様方向サンプル(axis 周り、cosThetaMax まで)。pdf = 1/(2π(1-cosθmax))。
float3 SampleCone(float3 axis, float cosThetaMax, float2 u)
{
    const float cosTheta = 1.0 - u.x * (1.0 - cosThetaMax);
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    const float phi = TWO_PI * u.y;
    float3 t, b;
    BuildOrthonormalBasis(axis, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + axis * cosTheta);
}

// ===== ヒットシェーディング(サーフェス取得)=====

struct PtSurface
{
    float3 position;   // ワールドヒット位置(三角形平面上)
    float3 safeOrigin; // 二次レイ(シャドウ/バウンス)の原点。ターミネータ補正でスムーズ仮想面の
                       // 上へ持ち上げ済み+幾何法線イプシロン(自己交差・面アクネの両方を防ぐ)
    float3 normal;     // シェーディング法線(頂点法線の重心補間。レイ側へ反転済み)
    float3 geoNormal;  // 幾何法線(三角形平面。レイ側へ反転済み)
    float3 albedo;     // ベースカラー(テクスチャ込み)
    float3 emissive;   // 発光(マテリアルのヒット面を焼いた値。焼いていなければ 0。RtSurfaceBake.md)
    float roughness;
    float metallic;
    bool subsurface;   // 肌(体積内のランダムウォークで拡散を解く)
    uint profileSlot;  // 肌のプロファイルの枠番号
};

// ヒット点のサーフェス属性を取得する。生成マテリアルはヒット面を焼いた値(ベースカラー・発光・粗さ・金属。RtSurfaceBake.md)、
// 焼く前はテーブルの所在から共有マテリアルバッファを読む(ZnShaders.Scene.RayTracing の RtEvaluateBaseColor)。
// materialFlags bit0=1(既定マテリアルレイアウト GpuMaterial 32B)なら粗さ・金属度もブロックから読み、焼いていない生成マテリアルは既定の粗さ。
// objectToWorld = 方向(共変。ターミネータ補正の持ち上げベクトル)用 /
// worldToObject = 法線(反変。row-vector 積 = 逆転置で非一様スケールでも正しい)用。
PtSurface FetchSurface(uint entryIndex, uint primitiveIndex, float2 bary,
    float3 rayOrigin, float3 rayDir, float hitT, float3x3 objectToWorld, float3x3 worldToObject)
{
    const RtShadeTable shadeTable = PtShadeTable();
    const RtShadeEntry entry = LoadRtShadeEntry(shadeTable, entryIndex);

    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();

    const uint i0 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 0);
    const uint i1 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 1);
    const uint i2 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 2);

    const MeshVertex v0 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i0 * kMeshVertexStrideBytes);
    const MeshVertex v1 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i1 * kMeshVertexStrideBytes);
    const MeshVertex v2 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i2 * kMeshVertexStrideBytes);
    const float3 p0 = v0.position;
    const float3 p1 = v1.position;
    const float3 p2 = v2.position;
    const float3 n0 = v0.normal;
    const float3 n1 = v1.normal;
    const float3 n2 = v2.normal;
    const float2 uv0 = v0.uv;
    const float2 uv1 = v1.uv;
    const float2 uv2 = v2.uv;

    const float w = 1.0 - bary.x - bary.y;
    const float2 uv = uv0 * w + uv1 * bary.x + uv2 * bary.y;

    PtSurface s;
    s.position = rayOrigin + rayDir * hitT;

    // 幾何法線 = 三角形平面。法線は反変 = WorldToObject の row-vector 積(逆転置。非一様スケール
    // でも歪まない)。両面扱い: レイの入射側へ反転する。
    const float3 ngRaw = normalize(mul(cross(p1 - p0, p2 - p0), worldToObject));
    const float sideFlip = (dot(ngRaw, rayDir) > 0.0) ? -1.0 : 1.0; // 裏面ヒットなら基準を反転
    const float3 ng = ngRaw * sideFlip;
    s.geoNormal = ng;

    // シェーディング法線 = 頂点法線の重心補間(ラスタの G-Buffer と同じスムーズシェーディング。
    // 幾何法線だと低ポリ曲面(カーテン等)が面ごとのフラット陰影=カクカクになる)。
    // 幾何法線と同じ側へ揃える(両面ジオメトリで裏を向いた頂点法線の対策)。
    float3 ns = normalize(mul(n0 * w + n1 * bary.x + n2 * bary.y, worldToObject));
    ns = (dot(ns, ng) < 0.0) ? -ns : ns;
    s.normal = ns;

    // ---- シャドウターミネータ補正: 二次レイの原点をスムーズ仮想面の上へ持ち上げる。 ----
    // 補間法線を使うと「滑らかな面」を装うが、実ジオメトリは平面タイルのままなので、シャドウレイが
    // 自分/隣接三角形にヒットして三角形状のセルフシャドウ(アクネ)が出る。対策として、ヒット点を
    // 各頂点の接平面(頂点位置+頂点法線)へ射影し重心座標でブレンドした点=補間法線が定義する
    // 仮想曲面上の点を二次レイの原点にする。持ち上げのみ(min(0,·) で平面より下へは押し込まない)。
    // 計算はオブジェクト空間の補正ベクトルだけ行い回転(3x3)で変換する=translation 不要。
    {
        const float3 pObj = p0 * w + p1 * bary.x + p2 * bary.y; // オブジェクト空間のヒット点
        const float3 vn0 = normalize(n0) * sideFlip;            // シェーディング側の頂点法線
        const float3 vn1 = normalize(n1) * sideFlip;
        const float3 vn2 = normalize(n2) * sideFlip;
        const float3 lift0 = -min(0.0, dot(pObj - p0, vn0)) * vn0; // 各接平面より下なら持ち上げ
        const float3 lift1 = -min(0.0, dot(pObj - p1, vn1)) * vn1;
        const float3 lift2 = -min(0.0, dot(pObj - p2, vn2)) * vn2;
        const float3 liftObj = lift0 * w + lift1 * bary.x + lift2 * bary.y;
        // objectToWorld は量子化格子→ワールド(model × 32767·step)。liftObj はデクォンタイズ済みの
        // メートル空間なので、格子スケールで割ってから掛けないと持ち上げ量が 32767·step 倍(既定 ≈16 倍)
        // に膨らみ、二次レイの原点が面から浮いて接触影の剥離/薄物のリークになる。
        const float quantScale = 32767.0 * asfloat(vertices.Load(12)); // 頂点ヘッダの step(TLAS 変換に畳んだ側)
        s.safeOrigin = s.position + mul(objectToWorld, liftObj / max(quantScale, 1.0e-12)) + ng * kRayOffset;
    }

    // マテリアル。ベースカラーは所在(テクスチャ × 動的係数 × 定数)から読む。
    s.albedo = RtEvaluateBaseColor(shadeTable, entry, primitiveIndex, bary, uv, gPtLinearWrap, 0.0);
    s.roughness = 0.7;
    s.metallic = 0.0;
    if ((entry.materialFlags & kRtMaterialDefaultLayout) != 0 && gPathTracer.materialBufferIndex != kInvalidIndex)
    {
        DescriptorHandle<ByteAddressBuffer> matHandle = (DescriptorHandle<ByteAddressBuffer>)gPathTracer.materialBufferIndex;
        ByteAddressBuffer materials = matHandle;
        const float2 rm = asfloat(materials.Load2(entry.materialParamOffset + 16)); // GpuMaterial: roughness, metallic
        s.roughness = rm.x;
        s.metallic = rm.y;
    }
    const float2 bakedRoughMetal = RtEvaluateRoughMetal(entry, primitiveIndex, bary, uv, gPtLinearWrap, 0.0,
        float2(s.roughness, s.metallic));
    s.roughness = bakedRoughMetal.x;
    s.metallic = bakedRoughMetal.y;
    s.emissive = RtEvaluateEmissive(entry, primitiveIndex, bary, uv, gPtLinearWrap, 0.0);
    s.roughness = max(s.roughness, kMinRoughness);
    // 肌: 表と歩数の上限があるときだけ(無ければ拡散面として描く = ぼかし無しの参照)。
    s.subsurface = (entry.materialFlags & kRtMaterialSubsurface) != 0
        && gPathTracer.sssProfileBufferIndex != kInvalidIndex && gPathTracer.sssMaxSteps > 0;
    s.profileSlot = (entry.materialFlags >> kRtMaterialSubsurfaceSlotShift) & 0xFFu;
    return s;
}

// ===== BSDF(評価・サンプリング・pdf)=====
// 評価はラスタ(DeferredLighting)と同じ GGX(SpecularD/V/F)+ Lambert。サンプリングは
// cosine 拡散 / GGX VNDF スペキュラのローブ選択で、pdf はローブ選択確率込みの混合密度。

struct BsdfContext
{
    float3 diffuseColor; // albedo × (1-metallic)
    float3 f0;           // lerp(0.04, albedo, metallic)
    float alpha;         // roughness²
    float pSpecular;     // スペキュラローブの選択確率
};

BsdfContext MakeBsdfContext(PtSurface s)
{
    BsdfContext c;
    c.diffuseColor = s.albedo * (1.0 - s.metallic);
    c.f0 = lerp(float3(0.04, 0.04, 0.04), s.albedo, s.metallic);
    c.alpha = s.roughness * s.roughness;
    // ローブ選択: 拡散/スペキュラの相対エネルギーで配分(両方あるときは 0.1..0.9 に制限)。
    const float wDiffuse = Luminance(c.diffuseColor);
    const float wSpecular = Luminance(c.f0);
    const float total = wDiffuse + wSpecular;
    c.pSpecular = (total > 1e-6) ? clamp(wSpecular / total, 0.1, 0.9) : 0.0;
    return c;
}

// 方向 l に対する BSDF サンプリング pdf(ローブ混合)。MIS 重みと throughput 更新に使う。
float BsdfPdf(BsdfContext c, float3 n, float3 v, float3 l)
{
    const float nDotL = dot(n, l);
    const float nDotV = max(dot(n, v), 1e-4);
    if (nDotL <= 0.0)
    {
        return 0.0;
    }
    const float pdfDiffuse = nDotL * INV_PI;
    const float3 h = normalize(v + l);
    const float nDotH = saturate(dot(n, h));
    // VNDF pdf: D(h)・G1(v) / (4・NoV)。
    const float pdfSpecular = SpecularD(c.alpha, nDotH) * SmithG1(c.alpha, nDotV) / (4.0 * nDotV);
    return lerp(pdfDiffuse, pdfSpecular, c.pSpecular);
}

// BSDF 評価 f(v,l)(cosine 項なし)。NEE と BSDF サンプル経路の両方で使う。
float3 BsdfEval(BsdfContext c, float3 n, float3 v, float3 l)
{
    const float nDotL = dot(n, l);
    const float nDotV = max(dot(n, v), 1e-4);
    if (nDotL <= 0.0)
    {
        return 0.0;
    }
    const float3 h = normalize(v + l);
    const float nDotH = saturate(dot(n, h));
    const float lDotH = saturate(dot(l, h));
    const float3 specular = SpecularD(c.alpha, nDotH) * SpecularV(c.alpha, nDotV, nDotL) * SpecularF(c.f0, lDotH);
    return c.diffuseColor * Diffuse() + specular;
}

// BSDF サンプリング(ローブ選択)。戻り値 = サンプル方向、outPdf = 混合 pdf。pdf<=0 は棄却。
float3 SampleBsdf(BsdfContext c, float3 n, float3 v, inout uint rng, out float outPdf)
{
    float3 t, b;
    BuildOrthonormalBasis(n, t, b);
    const float3 vLocal = float3(dot(v, t), dot(v, b), dot(v, n));

    float3 lLocal;
    if (RandFloat(rng) < c.pSpecular)
    {
        const float3 h = SampleGgxVndf(vLocal, c.alpha, RandFloat2(rng));
        lLocal = reflect(-vLocal, h);
    }
    else
    {
        lLocal = SampleCosineHemisphere(RandFloat2(rng));
    }
    if (lLocal.z <= 0.0)
    {
        outPdf = 0.0;
        return float3(0.0, 0.0, 1.0);
    }
    const float3 l = normalize(t * lLocal.x + b * lLocal.y + n * lLocal.z);
    outPdf = BsdfPdf(c, n, v, l);
    return l;
}

// ===== 肌: 体積内のランダムウォーク(Docs/Design/SubsurfaceScattering.md §8.10)=====
// 目的は正解比較(画面空間のぼかし + 透過が、同じプロファイルでどれだけ合っているか)。実時間の経路ではない。
//
// 媒質の係数はプロファイルの拡散距離 d と表面のアルベド A から決める:
//  - 平均自由行程 ℓ = d × s(A)、s(A) = 1.85 − A + 7|A − 0.8|³(Christensen & Burley 2015 の、平均自由行程で
//    指定するときの当てはめ式)。消散係数 σt = 1 / ℓ。
//  - 単一散乱アルベド α = 1 − (4.09712 + 4.20863 A − √(9.59217 + 41.6808 A + 17.7126 A²))²
//    (Chiang et al. 2016 "Practical and Controllable Subsurface Scattering for Production Path Tracing" の、
//    多重散乱後の反射率が A になる α の当てはめ)。
// 入口と出口は拡散透過(屈折は解かない)。位相関数は等方。距離のサンプルは色チャネルを経路の重みに比例して選び、
// 3 チャネルの密度の混合で割る(スペクトル MIS)。Subsurface Scale は 1 として扱う(RT 側に Scale の所在が無い)。

float3 SampleUniformSphere(float2 u)
{
    const float z = 1.0 - 2.0 * u.x;
    const float r = sqrt(max(1.0 - z * z, 0.0));
    const float phi = TWO_PI * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

// entry から媒質へ入り、出口の面(外向きの法線・二次レイの原点つき)を返す。throughput は媒質内の減衰で更新する。
// 歩数の上限に達したら、入口から拡散として出す(アルベドを掛ける。打ち切りの偏りは上限を上げれば減る)。
PtSurface SubsurfaceRandomWalk(RaytracingAccelerationStructure tlas, PtSurface entry, inout uint rng, inout float3 throughput)
{
    const SubsurfaceProfileGpu profile = LoadSubsurfaceProfile(gPathTracer.sssProfileBufferIndex, entry.profileSlot);
    const float3 albedo = clamp(entry.albedo, 0.01, 0.99);
    const float3 shape = 1.85 - albedo + 7.0 * pow(abs(albedo - 0.8), 3.0);
    const float3 sigmaT = 1.0 / max(profile.diffusionDistance * shape, 1e-6);
    const float3 root = 4.09712 + 4.20863 * albedo - sqrt(9.59217 + 41.6808 * albedo + 17.7126 * albedo * albedo);
    const float3 scatterAlbedo = saturate(1.0 - root * root);

    float3 t, b;
    BuildOrthonormalBasis(entry.normal, t, b);
    const float3 inLocal = SampleCosineHemisphere(RandFloat2(rng));
    float3 dir = -normalize(t * inLocal.x + b * inLocal.y + entry.normal * inLocal.z);
    float3 origin = entry.position - entry.geoNormal * kRayOffset;
    float3 weight = float3(1.0, 1.0, 1.0);

    for (uint walkStep = 0; walkStep < gPathTracer.sssMaxSteps; ++walkStep)
    {
        // チャネルを経路の重みに比例して選ぶ。
        const float3 channelWeight = max(throughput * weight, 1e-8);
        const float3 channelPdf = channelWeight / (channelWeight.x + channelWeight.y + channelWeight.z);
        const float pick = RandFloat(rng);
        const float sigmaPick = pick < channelPdf.x ? sigmaT.x : (pick < channelPdf.x + channelPdf.y ? sigmaT.y : sigmaT.z);
        const float travel = -log(max(1.0 - RandFloat(rng), 1e-12)) / sigmaPick;

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = dir;
        ray.TMin = 0.0;
        ray.TMax = travel;
        const RtHit hit = RtTraceClosest(tlas, ray, 0xFF, PtShadeTable(), gPtLinearWrap);
        if (hit.hit)
        {
            // 境界に届いた: 届く確率(チャネルごとの透過率)の混合で割る。
            const float3 transmittance = exp(-sigmaT * hit.t);
            weight *= transmittance / max(dot(channelPdf, transmittance), 1e-12);
            PtSurface exitHit = FetchSurface(hit.instanceId + hit.geometryIndex, hit.primitiveIndex, hit.barycentrics,
                origin, dir, hit.t, (float3x3)hit.objectToWorld, (float3x3)hit.worldToObject);
            // FetchSurface は法線をレイの来た側(= 媒質の内側)へ向ける。出口は外側なので反転する。
            exitHit.normal = -exitHit.normal;
            exitHit.geoNormal = -exitHit.geoNormal;
            exitHit.safeOrigin = exitHit.position + exitHit.geoNormal * kRayOffset;
            throughput *= weight;
            return exitHit;
        }
        // 散乱: 密度 σt e^{−σt t} の混合で割り、単一散乱アルベドを掛ける。
        const float3 transmittance = exp(-sigmaT * travel);
        weight *= scatterAlbedo * sigmaT * transmittance / max(dot(channelPdf, sigmaT * transmittance), 1e-12);
        origin += dir * travel;
        dir = SampleUniformSphere(RandFloat2(rng));
    }
    // 上限: 入口から拡散として出す。
    throughput *= entry.albedo;
    return entry;
}

// ===== 可視性(シャドウレイ)=====

RtShadeTable PtShadeTable()
{
    RtShadeTable table;
    table.srvIndex = gPathTracer.shadeTableIndex;
    table.offsetBytes = gPathTracer.shadeTableOffset;
    table.materialParamsSrv = gPathTracer.materialBufferIndex;
    return table;
}

bool IsOccluded(RaytracingAccelerationStructure tlas, float3 origin, float3 dir, float tMax)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = tMax;
    return RtTraceOcclusion(tlas, ray, 0xFF, PtShadeTable(), gPtLinearWrap);
}

// ===== NEE(次イベント推定)=====
// 全ライトから 1 灯を一様に選択(推定値 = 寄与 × ライト数)。太陽は円錐光として MIS、
// ポイント/スポットはデルタ光(BSDF サンプルでは当たらない)なので重み 1。

float3 SampleLightsNee(RaytracingAccelerationStructure tlas, BsdfContext c, PtSurface s, float3 v,
    float sunCosThetaMax, float sunSolidAngle, inout uint rng)
{
    const uint sunCount = (gPathTracer.directionalLightCount > 0) ? 1u : 0u;
    const uint lightCount = sunCount + gPathTracer.pointLightCount + gPathTracer.spotLightCount;
    if (lightCount == 0)
    {
        return 0.0;
    }
    const uint pick = min(uint(RandFloat(rng) * float(lightCount)), lightCount - 1);
    const float pickCountF = float(lightCount); // 1/pickPdf

    const float nDotV = max(dot(s.normal, v), 1e-4);
    const float3 shadowOrigin = s.safeOrigin; // ターミネータ補正済み(FetchSurface)

    if (pick < sunCount)
    {
        // ---- 太陽(円錐サンプル+MIS)。 ----
        const GpuDirectionalLight sun = LoadDirectionalLight(gPathTracer.directionalLightBufferIndex, 0);
        const float3 toSun = normalize(-sun.direction);
        const float3 l = SampleCone(toSun, sunCosThetaMax, RandFloat2(rng));
        const float nDotL = dot(s.normal, l);
        if (nDotL <= 0.0)
        {
            return 0.0;
        }
        if (IsOccluded(tlas, shadowOrigin, l, kRayTMax))
        {
            return 0.0;
        }
        // 放射輝度 = イルミナンス / 立体角(ディスク面内で一様)。ラスタの E·brdf·cos と一致する。
        const float3 sunRadiance = sun.color * (sun.intensity / sunSolidAngle);
        const float pdfLight = 1.0 / (sunSolidAngle * pickCountF); // 選択確率込み
        const float pdfBsdf = BsdfPdf(c, s.normal, v, l);
        const float misWeight = PowerHeuristic(pdfLight, pdfBsdf);
        return BsdfEval(c, s.normal, v, l) * nDotL * sunRadiance * (misWeight / pdfLight);
    }

    if (pick < sunCount + gPathTracer.pointLightCount)
    {
        // ---- ポイント(デルタ光。減衰はラスタと同じ falloff²)。 ----
        const GpuPointLight light = LoadPointLight(gPathTracer.pointLightBufferIndex, pick - sunCount);
        const float3 toLight = light.position - s.position;
        const float dist = length(toLight);
        if (dist <= 1e-4)
        {
            return 0.0;
        }
        const float3 l = toLight / dist;
        const float nDotL = dot(s.normal, l);
        const float attenuation = PointAttenuation(dist, light.radius);
        if (nDotL <= 0.0 || attenuation <= 0.0)
        {
            return 0.0;
        }
        if (IsOccluded(tlas, shadowOrigin, l, dist - kRayOffset))
        {
            return 0.0;
        }
        return BsdfEval(c, s.normal, v, l) * nDotL * light.color * (light.intensity * attenuation * pickCountF);
    }

    // ---- スポット(デルタ光。距離減衰 × 円錐減衰)。 ----
    const GpuSpotLight light = LoadSpotLight(gPathTracer.spotLightBufferIndex,
        pick - sunCount - gPathTracer.pointLightCount);
    const float3 toLight = light.position - s.position;
    const float dist = length(toLight);
    if (dist <= 1e-4)
    {
        return 0.0;
    }
    const float3 l = toLight / dist;
    const float nDotL = dot(s.normal, l);
    const float attenuation = PointAttenuation(dist, light.radius)
        * SpotConeAttenuation(light.direction, l, light.cosInner, light.cosOuter);
    if (nDotL <= 0.0 || attenuation <= 0.0)
    {
        return 0.0;
    }
    if (IsOccluded(tlas, shadowOrigin, l, dist - kRayOffset))
    {
        return 0.0;
    }
    return BsdfEval(c, s.normal, v, l) * nDotL * light.color * (light.intensity * attenuation * pickCountF);
}

// ===== メイン(1 ピクセル 1 パス)=====

[numthreads(8, 8, 1)]
[shader("compute")]
void CsPathTracer(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= gPathTracer.width || pixel.y >= gPathTracer.height)
    {
        return;
    }

    DescriptorHandle<RWTexture2D<float4>> outputHandle = (DescriptorHandle<RWTexture2D<float4>>)gPathTracer.outputUavIndex;
    RWTexture2D<float4> output = outputHandle;

    if (gPathTracer.tlasIndex == kInvalidIndex)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gPathTracer.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;

    // 乱数: ピクセル × 蓄積サンプル番号でシード(フレームレート非依存の決定的蓄積)。
    uint rng = PcgHash(pixel.x ^ PcgHash(pixel.y ^ PcgHash(gPathTracer.sampleIndex)));

    // カメラレイ(サブピクセルジッタ=蓄積で AA が収束する)。
    const float2 jitter = RandFloat2(rng);
    const float2 uv = (float2(pixel) + jitter) / float2(gPathTracer.width, gPathTracer.height);
    float3 rayOrigin = gViewParams.cameraWorldPos;
    float3 rayDir = CameraRayDirection(gViewParams.invViewProj, uv);

    // 太陽円錐の定数(NEE と BSDF ミスの両方で使う)。角半径はライトの値(ラスタと同じ円盤)。0 = 点方向指定でも
    // パストレーサは円錐サンプルに立体角が要るので実太陽の値へフォールバックする。
    float sunAngularRadius = kSunAngularRadius;
    if (gPathTracer.directionalLightCount > 0)
    {
        const GpuDirectionalLight sunLight = LoadDirectionalLight(gPathTracer.directionalLightBufferIndex, 0);
        if (sunLight.angularRadius > 0.0)
        {
            sunAngularRadius = sunLight.angularRadius;
        }
    }
    const float sunCosThetaMax = cos(sunAngularRadius);
    const float sunSolidAngle = TWO_PI * (1.0 - sunCosThetaMax);
    const uint sunCount = (gPathTracer.directionalLightCount > 0) ? 1u : 0u;
    const uint neeLightCount = sunCount + gPathTracer.pointLightCount + gPathTracer.spotLightCount;

    float3 radiance = 0.0;
    float3 throughput = 1.0;
    float prevBsdfPdf = -1.0; // <0 = 直前がカメラ/スペキュラでなく NEE 対象外(MIS 重み 1)

    for (uint bounce = 0; bounce <= gPathTracer.maxBounces; ++bounce)
    {
        RayDesc ray;
        ray.Origin = rayOrigin;
        ray.Direction = rayDir;
        ray.TMin = 0.0;
        ray.TMax = kRayTMax;
        const RtHit hit = RtTraceClosest(tlas, ray, 0xFF, PtShadeTable(), gPtLinearWrap);

        if (!hit.hit)
        {
            // ---- ミス: 空(キューブ)+ 太陽ディスク(NEE との MIS)。 ----
            if (gPathTracer.skyCubeIndex != kInvalidIndex)
            {
                DescriptorHandle<TextureCube<float4>> skyHandle = (DescriptorHandle<TextureCube<float4>>)gPathTracer.skyCubeIndex;
                TextureCube<float4> sky = skyHandle;
                radiance += throughput * sky.SampleLevel(gPtLinearClamp, rayDir, 0.0).rgb;
            }
            if (sunCount > 0)
            {
                const GpuDirectionalLight sun = LoadDirectionalLight(gPathTracer.directionalLightBufferIndex, 0);
                const float3 toSun = normalize(-sun.direction);
                if (dot(rayDir, toSun) >= sunCosThetaMax)
                {
                    const float3 sunRadiance = sun.color * (sun.intensity / sunSolidAngle);
                    // 直前が BSDF サンプルなら NEE(円錐)との MIS 重み。カメラレイは重み 1(ディスクが見える)。
                    const float pdfLight = 1.0 / (sunSolidAngle * float(max(neeLightCount, 1u)));
                    const float misWeight = (prevBsdfPdf > 0.0) ? PowerHeuristic(prevBsdfPdf, pdfLight) : 1.0;
                    radiance += throughput * sunRadiance * misWeight;
                }
            }
            break;
        }

        // ---- ヒット: サーフェス取得 → NEE → BSDF サンプルで次レイへ。 ----
        const uint entryIndex = hit.instanceId + hit.geometryIndex;
        const PtSurface surface = FetchSurface(entryIndex, hit.primitiveIndex,
            hit.barycentrics, rayOrigin, rayDir, hit.t,
            (float3x3)hit.objectToWorld,
            (float3x3)hit.worldToObject);
        const float3 v = -rayDir;
        const BsdfContext bsdf = MakeBsdfContext(surface);
        // 発光面(焼いた発光)。発光面への光源サンプリング(NEE)は無いので、BSDF サンプルで当たった分をそのまま足す。
        radiance += throughput * surface.emissive;

        if (surface.subsurface)
        {
            // ---- 肌: 鏡面は表面で、拡散は体積内のランダムウォークで解く。 ----
            BsdfContext specular = bsdf; // 拡散を抜いた鏡面だけの BSDF
            specular.diffuseColor = float3(0.0, 0.0, 0.0);
            specular.pSpecular = 1.0;
            radiance += throughput * SampleLightsNee(tlas, specular, surface, v, sunCosThetaMax, sunSolidAngle, rng);
            if (bounce == gPathTracer.maxBounces)
            {
                break;
            }
            if (bounce >= 3)
            {
                const float q = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
                if (RandFloat(rng) >= q)
                {
                    break;
                }
                throughput /= q;
            }
            // 鏡面で跳ねるか、媒質へ入るか(フレネルで配分)。
            const float3 fresnel = SpecularF(bsdf.f0, saturate(dot(surface.normal, v)));
            const float pReflect = clamp(Luminance(fresnel), 0.1, 0.9);
            if (RandFloat(rng) < pReflect)
            {
                float specularPdf;
                const float3 l = SampleBsdf(specular, surface.normal, v, rng, specularPdf);
                if (specularPdf <= 1e-8 || dot(surface.geoNormal, l) <= 0.0)
                {
                    break;
                }
                throughput *= BsdfEval(specular, surface.normal, v, l) * (dot(surface.normal, l) / (specularPdf * pReflect));
                prevBsdfPdf = specularPdf * pReflect;
                rayOrigin = surface.safeOrigin;
                rayDir = l;
                continue;
            }
            throughput *= (1.0 - fresnel) / (1.0 - pReflect);
            const PtSurface exitSurface = SubsurfaceRandomWalk(tlas, surface, rng, throughput);
            // 出口は拡散透過(アルベドは媒質の係数に入っている = ここでは 1): 直接光を足し、余弦で次のレイを出す。
            BsdfContext exitBsdf;
            exitBsdf.diffuseColor = float3(1.0, 1.0, 1.0);
            exitBsdf.f0 = float3(0.0, 0.0, 0.0);
            exitBsdf.alpha = 1.0;
            exitBsdf.pSpecular = 0.0;
            radiance += throughput * SampleLightsNee(tlas, exitBsdf, exitSurface, exitSurface.normal, sunCosThetaMax, sunSolidAngle, rng);
            float exitPdf;
            const float3 exitDir = SampleBsdf(exitBsdf, exitSurface.normal, exitSurface.normal, rng, exitPdf);
            if (exitPdf <= 1e-8 || dot(exitSurface.geoNormal, exitDir) <= 0.0)
            {
                break;
            }
            // Lambert(アルベド 1)× cos / pdf = 1。
            prevBsdfPdf = exitPdf;
            rayOrigin = exitSurface.safeOrigin;
            rayDir = exitDir;
            continue;
        }

        radiance += throughput * SampleLightsNee(tlas, bsdf, surface, v, sunCosThetaMax, sunSolidAngle, rng);

        if (bounce == gPathTracer.maxBounces)
        {
            break;
        }

        // ロシアンルーレット(3 バウンス以降。throughput に比例した継続確率)。
        if (bounce >= 3)
        {
            const float q = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (RandFloat(rng) >= q)
            {
                break;
            }
            throughput /= q;
        }

        float bsdfPdf;
        const float3 l = SampleBsdf(bsdf, surface.normal, v, rng, bsdfPdf);
        if (bsdfPdf <= 1e-8)
        {
            break;
        }
        if (dot(surface.geoNormal, l) <= 0.0)
        {
            break; // シェーディング法線半球でも幾何面の下へ向かうサンプルは追跡しない(即時自己ヒット/暗化の元)
        }
        const float nDotL = dot(surface.normal, l);
        throughput *= BsdfEval(bsdf, surface.normal, v, l) * (nDotL / bsdfPdf);
        prevBsdfPdf = bsdfPdf;

        rayOrigin = surface.safeOrigin; // ターミネータ補正済み(FetchSurface)
        rayDir = l;
    }

    // ファイアフライ・クランプ(任意。0 = 無効=完全無バイアス)。
    if (gPathTracer.radianceClamp > 0.0)
    {
        radiance = min(radiance, gPathTracer.radianceClamp.xxx);
    }
    // NaN/Inf ガード(蓄積を汚染すると回復不能)。
    radiance = select(isfinite(radiance), radiance, float3(0.0, 0.0, 0.0));

    // ---- 逐次平均で蓄積。 ----
    float3 mean = radiance;
    if (gPathTracer.historyValid != 0 && gPathTracer.sampleIndex > 0)
    {
        DescriptorHandle<Texture2D<float4>> prevHandle = (DescriptorHandle<Texture2D<float4>>)gPathTracer.prevIndex;
        Texture2D<float4> prev = prevHandle;
        const float3 prevMean = prev.Load(int3(pixel, 0)).rgb;
        mean = lerp(prevMean, radiance, 1.0 / float(gPathTracer.sampleIndex + 1));
    }
    output[pixel] = float4(mean, 1.0);
}
