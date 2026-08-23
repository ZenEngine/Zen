// Stochastic Screen-Space Reflections(SSR)。
//
// 構成(いずれも確立した定石の組み合わせ):
//   1. CsSsrTrace    : GGX VNDF で反射レイを 1px 1 本サンプルし([Heitz 2018]、r.SSR.Stochastic=0 で
//                      ミラー)、**Hi-Z ピラミッド**([Uludag, GPU Pro 5])をスクリーン空間で走査して
//                      交点を求める。出力 = {hitUV, pdf, 信頼度}。
//   2. CsSsrResolve  : 近傍ピクセルのレイを BRDF 重み(D_local/pdf_neighbor)で再利用して分散を潰し
//                      ([Stachowiak, SIGGRAPH 2015])、交点色は**前フレーム HDR** を交点の再投影で引く
//                      (今フレームのライティング結果は順序上まだ無い = 1 フレーム遅れの標準トリック)。
//   3. CsSsrTemporal : サーフェス再投影 + 近傍クランプのテンポラル蓄積(雲/TAA と同型)。
//   出力(rgb=放射輝度, a=信頼度)はライティングの EvaluateAmbientIbl が**最上層**として合成する
//   (信頼度 lerp。外れたらローカルプローブ → スカイへフォールバック = 反射の層構造)。
//
// reverse-Z 無限遠射影の重要な性質: 格納深度 = near/viewZ で、**3D 直線上の点の深度はスクリーン空間で
// 線形**(1/viewZ がスクリーン線形なため)。よって (uv, depth) の線形マーチが厳密に正しく、
// ステップ毎の透視補正が不要になる。
// Hi-Z は **Max 縮小**(reverse-Z ではタイル内の最近サーフェス = 最大値)。レイがタイルの最近面より
// 手前(depth 大)ならタイル全体をスキップできる。

import ZnShaders.Core.Normal;   // OctDecode(G-Buffer 法線)
import ZnShaders.Core.Math;     // PI(正典)
import ZnShaders.Core.Sampling; // SampleGgxVndf / SmithG1 / BuildOrthonormalBasis(正典)

// パス定数(b2)。全エントリ共有の superset(SSAO 方式)。C++ は生成ミラーを充填する。
struct SsrConstants
{
    float4x4 viewProj;      // world → clip(ジッタ入り = 深度と同じ行列)
    float4x4 invViewProj;   // clip → world(ジッタ入り。トレース = 深度バッファと整合する側)
    float4x4 invViewProjUnjittered; // 現フレーム unjittered clip → world(prevViewProj への再投影用)
    float4x4 prevViewProj;  // 前フレーム(unjittered 規約)

    float3 cameraPos;
    float nearPlane;

    uint width;             // 出力解像度(= G-Buffer 解像度)
    uint height;
    uint hzbWidth;          // Hi-Z mip0 の幅(= 深度を 2 冪へ切り上げた半分。シフトでの mip サイズ計算が厳密)
    uint hzbHeight;

    uint depthSrv;          // シーン深度(フル解像度・reverse-Z)
    uint normalSrv;         // G-Buffer 法線(RG16F oct)
    uint rmSrv;             // G-Buffer roughness/metallic
    uint hzbSrv;            // Hi-Z(R32F・Max 縮小・mip0 = 約半解像度の 2 冪)

    uint hzbMipCount;
    uint intersectUav;      // trace 出力(RGBA16F: hitUV, pdf, 信頼度)
    uint intersectSrv;      // resolve 入力
    uint prevColorSrv;      // 前フレーム HDR シーンカラー

    uint resolvedUav;       // resolve 出力(RGBA16F: rgb, 信頼度)
    uint resolvedSrv;       // temporal 入力
    uint historySrv;        // SSR テンポラル履歴(prev)
    uint outputUav;         // temporal 出力(= 履歴 cur = ライティングが読む term)

    uint sourceColorSrv;    // CsSsrCopyColor: コピー元(今フレーム最終 HDR)
    uint frameIndex;        // ノイズ位相(TAA が均す)
    uint stochastic;        // 1 = VNDF サンプル / 0 = ミラー
    uint historyValid;      // 0 = 履歴なし(初回/リサイズ)= 蓄積せず今回値

    float thickness;        // ヒット許容厚み(view 空間 m)
    float maxRoughness;     // これ以上のラフネスは SSR を諦める(プローブ層へ)
    uint maxSteps;          // Hi-Z 走査の反復上限
    float _pad0;
};
ConstantBuffer<SsrConstants> gSsr : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp。
SamplerState gSsrLinearClamp : register(s2);

static const uint kInvalidIndex = 0xFFFFFFFF;

//----------------------------------------------------------------------
// 共通ヘルパ
//----------------------------------------------------------------------

float LoadDepth(int2 pixel)
{
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gSsr.depthSrv;
    return depthTex.Load(int3(pixel, 0));
}

float3 LoadNormal(int2 pixel)
{
    Texture2D<float2> normalTex = (DescriptorHandle<Texture2D<float2>>)gSsr.normalSrv;
    return OctDecode(normalTex.Load(int3(pixel, 0)).xy);
}

float LoadRoughness(int2 pixel)
{
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gSsr.rmSrv;
    return rmTex.Load(int3(pixel, 0)).x;
}

float3 ReconstructWorld(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 world = mul(gSsr.invViewProj, float4(ndc, depth, 1.0));
    return world.xyz / world.w;
}

/**
* unjittered 空間でのワールド復元。unjittered な prevViewProj へ再投影する経路(resolve の
* 前フレーム色取得 / temporal の履歴取得)はこちらを使わないと、ジッタ入り invViewProj との
* 混在でジッタ位相ぶんの誤差が毎フレーム振動して履歴がぼける。
*/
float3 ReconstructWorldUnjittered(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 world = mul(gSsr.invViewProjUnjittered, float4(ndc, depth, 1.0));
    return world.xyz / world.w;
}

/** world → (uv, depth)。w <= 0(カメラ背後)は呼び出し側で先にクリップしておくこと。 */
float3 ProjectToUvDepth(float3 world)
{
    const float4 clip = mul(gSsr.viewProj, float4(world, 1.0));
    const float3 ndc = clip.xyz / clip.w;
    return float3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, ndc.z);
}

/** reverse-Z 無限遠: 深度 → view 距離(線形化)。 */
float LinearViewZ(float depth)
{
    return gSsr.nearPlane / max(depth, 1.0e-7);
}

// スクリーン座標駆動の擬似乱数(interleaved gradient noise + フレーム位相)。TAA が時間方向に均す。
float InterleavedNoise(float2 pixel, uint offset)
{
    const float2 shifted = pixel + float2(offset * 5.588238, offset * 5.588238);
    return frac(52.9829189 * frac(dot(shifted, float2(0.06711056, 0.00583715))));
}

//----------------------------------------------------------------------
// GGX VNDF サンプリング([Heitz 2018])— SampleGgxVndf / SmithG1 / BuildOrthonormalBasis は
// ZnShaders.Core.Sampling(正典)。ここに残すのは SSR 固有の D(resolve 重みの数値と一体)のみ。
//----------------------------------------------------------------------

float GgxD(float noh, float alpha)
{
    const float a2 = alpha * alpha;
    const float d = noh * noh * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1.0e-7);
}

/** VNDF サンプルの L 方向 pdf = D·G1 / (4·NoV)。 */
float VndfPdf(float noh, float nov, float alpha)
{
    return GgxD(noh, alpha) * SmithG1(alpha, nov) / max(4.0 * nov, 1.0e-7);
}

//----------------------------------------------------------------------
// Hi-Z トレース
//----------------------------------------------------------------------

float LoadHzb(int2 cell, uint mip)
{
    Texture2D<float> hzb = (DescriptorHandle<Texture2D<float>>)gSsr.hzbSrv;
    return hzb.Load(int3(cell, int(mip)));
}

/**
* Hi-Z mip の実寸法。D3D の mip チェーンは各段 floor で縮む(NPOT で /2 と一致しない)ため、
* exp2 割りの小数寸法を使うとセル境界が実テクセル境界からずれ、右端/下端で mip 範囲外を
* Load して 0(= Max ピラミッドでは「サーフェスなし」)が返り、レイが実ジオメトリを素通りする。
*/
float2 HzbMipCellCount(uint mip)
{
    return float2(float(max(gSsr.hzbWidth >> mip, 1u)), float(max(gSsr.hzbHeight >> mip, 1u)));
}

/**
* position が属するセル(cellCount 分割)の境界を出る t(DDA)。origin+direction·t のセグメント基準。
* 返り値には境界を確実に越えるための余白を足す。余白は **越える軸のセル 1 個分の t の 1/1024**
* (uv 位置で見てセル幅の 1/1024 = 4K 幅でも 2.5e-7 > uv の ulp)で、セル寸法と direction に追従させる。
* t 空間固定の ε(旧 1e-5)だと direction.xy が小さい(消失点方向・レイ全長が数セルの)レイで
* 位置が境界を越えられず、同じセルを再評価し続けて maxSteps を使い切る = 偽ミスになっていた。
*/
float CellExitT(float3 origin, float3 direction, float2 crossOffset, float tMax,
    float2 position, float2 cellCount, float currentT)
{
    const float2 cell = floor(position * cellCount);
    const float2 edge = (cell + crossOffset) / cellCount;
    float exitT = tMax;
    float margin = 0.0;
    if (abs(direction.x) > 1.0e-7)
    {
        const float tx = (edge.x - origin.x) / direction.x;
        if (tx < exitT)
        {
            exitT = tx;
            margin = 1.0 / (cellCount.x * abs(direction.x)) * (1.0 / 1024.0);
        }
    }
    if (abs(direction.y) > 1.0e-7)
    {
        const float ty = (edge.y - origin.y) / direction.y;
        if (ty < exitT)
        {
            exitT = ty;
            margin = 1.0 / (cellCount.y * abs(direction.y)) * (1.0 / 1024.0);
        }
    }
    return max(exitT, currentT) + margin;
}

/**
* (uv, depth) 空間の Hi-Z 走査。origin から direction(正規化不要・終端まで t=1)を進め、
* ヒットで true(outHitUv / outHitT)。reverse-Z: レイがセルの最近サーフェス(Max)より手前
* (depth 大)ならセル全体を安全にスキップ → mip を粗く。潜在ヒットなら mip を細かく、mip0 で厚み判定。
*/
bool TraceHiZ(float3 origin, float3 direction, out float2 outHitUv, out float outHitT)
{
    outHitUv = float2(0.0, 0.0);
    outHitT = 0.0;

    // uv 範囲 [0,1] へのクリップ(スクリーン外へ出る t を上限に)。
    float tMax = 1.0;
    if (abs(direction.x) > 1.0e-7)
    {
        const float edge = direction.x > 0.0 ? 1.0 : 0.0;
        tMax = min(tMax, (edge - origin.x) / direction.x);
    }
    if (abs(direction.y) > 1.0e-7)
    {
        const float edge = direction.y > 0.0 ? 1.0 : 0.0;
        tMax = min(tMax, (edge - origin.y) / direction.y);
    }
    if (tMax <= 0.0)
    {
        return false;
    }

    const float2 hzbSize = float2(float(gSsr.hzbWidth), float(gSsr.hzbHeight));
    const float2 crossOffset = float2(direction.x >= 0.0 ? 1.0 : 0.0, direction.y >= 0.0 ? 1.0 : 0.0);

    uint mip = 0;
    // **自セルからの脱出**(自己交差防止): 開始点はレイの発射面そのもの(rayZ == surfaceZ)なので、
    // mip0 の自セルを抜けてから走査を始める(抜けないと厚み判定が即「自分」にヒットする)。
    float t = CellExitT(origin, direction, crossOffset, tMax, origin.xy, hzbSize, 1.0e-4);
    uint iteration = 0;

    while (iteration < gSsr.maxSteps && t < tMax)
    {
        ++iteration;
        const float3 pos = origin + direction * t;
        const float2 cellCount = HzbMipCellCount(mip);
        const int2 cell = clamp(int2(floor(pos.xy * cellCount)), int2(0, 0), int2(cellCount) - 1);
        const float tExit = CellExitT(origin, direction, crossOffset, tMax, pos.xy, cellCount, t);

        const float cellClosest = LoadHzb(cell, mip); // セル内の最近サーフェス(Max)
        // セル区間内でレイが最も奥へ行く点(深度が最小になる側)で比較する = 保守的。
        const float zAtExit = origin.z + direction.z * min(tExit, tMax);
        const float zDeepest = min(pos.z, zAtExit);

        if (zDeepest > cellClosest)
        {
            // セル区間全体が最近サーフェスより手前 → セルをスキップして粗く。
            t = tExit;
            mip = min(mip + 1, gSsr.hzbMipCount - 1);
            continue;
        }
        if (mip > 0)
        {
            mip -= 1; // 潜在ヒット → 細分化(前進しない)
            continue;
        }

        // mip0: フル解像度テクセル単位の DDA で厚み判定(Hi-Z mip0 は半解像度なので最終判定は実深度)。
        // 判定はテクセル区間 [pos.z, zAtExitFine] 全体で行う(入口 1 点だけだと、掠めるレイや深度勾配の
        // 急な面でテクセル内部の交差を取りこぼして穴になる)。区間の粒度を深度サンプルと同じ
        // 1 テクセルに揃えるのが重要: 半解像度セル区間を入口 1 サンプルと比べると、床すれすれの
        // レイが「先の区間の深度到達」を「手前のテクセルの床」と誤マッチして自己ヒットする。
        const float2 fineCellCount = float2(float(gSsr.width), float(gSsr.height));
        const int2 pixel = clamp(int2(pos.xy * fineCellCount), int2(0, 0), int2(fineCellCount) - 1);
        const float tExitFine = CellExitT(origin, direction, crossOffset, tMax, pos.xy, fineCellCount, t);
        const float surface = LoadDepth(pixel);
        const float zAtExitFine = origin.z + direction.z * min(tExitFine, tMax);
        const float surfaceLinear = LinearViewZ(surface);
        const float rayNearLinear = LinearViewZ(max(pos.z, zAtExitFine)); // 区間内で最も手前
        const float rayFarLinear = LinearViewZ(min(pos.z, zAtExitFine)); // 区間内で最も奥
        if (surface > 0.0 && rayFarLinear >= surfaceLinear - 1.0e-4
            && rayNearLinear <= surfaceLinear + gSsr.thickness)
        {
            outHitUv = pos.xy;
            outHitT = t;
            return true;
        }
        // 薄い遮蔽物の背後へ抜けた(または半解像度セルの偽陽性)→ 1 テクセル進んで続行
        // (スキップ可能になれば次の反復で Hi-Z が再び粗くする)。
        t = tExitFine;
    }
    return false;
}

//----------------------------------------------------------------------
// 1. トレース
//----------------------------------------------------------------------

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrTrace(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.intersectUav;

    const float depth = LoadDepth(pixel);
    const float roughness = LoadRoughness(pixel);
    if (depth <= 0.0 || roughness > gSsr.maxRoughness) // 空 or ラフすぎ(プローブ層に任せる)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float2 uv = (float2(pixel) + 0.5) / float2(float(gSsr.width), float(gSsr.height));
    const float3 worldPos = ReconstructWorld(uv, depth);
    const float3 normal = LoadNormal(pixel);
    const float3 view = normalize(gSsr.cameraPos - worldPos);

    // レイ方向: VNDF サンプル(ミラー方向まわりの GGX ローブ)or ミラー。
    float3 rayDir;
    float pdf = 1.0;
    if (gSsr.stochastic != 0 && roughness > 0.02)
    {
        const float alpha = max(roughness * roughness, 1.0e-3);
        float3 tangent;
        float3 bitangent;
        BuildOrthonormalBasis(normal, tangent, bitangent);
        const float3 viewTangent = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
        const float2 u = float2(InterleavedNoise(float2(pixel), gSsr.frameIndex % 64),
            InterleavedNoise(float2(pixel.yx), (gSsr.frameIndex * 3 + 1) % 64));
        const float3 halfTangent = SampleGgxVndf(viewTangent, alpha, u);
        const float3 halfWorld = tangent * halfTangent.x + bitangent * halfTangent.y + normal * halfTangent.z;
        rayDir = reflect(-view, halfWorld);
        const float noh = saturate(dot(normal, halfWorld));
        const float nov = saturate(dot(normal, view));
        pdf = VndfPdf(noh, nov, alpha);
    }
    else
    {
        rayDir = reflect(-view, normal);
    }
    if (dot(rayDir, normal) <= 1.0e-4) // 面の下へ向かうサンプルは棄却
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // レイ終端(world)。カメラ側へ向かう場合は near 平面手前でクリップして射影を守る。
    const float kMaxDistance = 100.0;
    float rayLength = kMaxDistance;
    {
        // viewZ(深度の線形化と同じ量)= 射影行列の w。前方成分で near 到達距離を求める。
        const float4 clipDir = mul(gSsr.viewProj, float4(rayDir, 0.0));
        const float wSlope = clipDir.w; // viewZ の変化率
        const float wStart = gSsr.nearPlane / depth;
        if (wSlope < 0.0)
        {
            rayLength = min(rayLength, (gSsr.nearPlane * 1.05 - wStart) / wSlope);
        }
    }
    const float3 origin = float3(uv, depth);
    const float3 endPoint = ProjectToUvDepth(worldPos + rayDir * max(rayLength, 1.0e-3));
    const float3 direction = endPoint - origin;

    float2 hitUv;
    float hitT;
    if (!TraceHiZ(origin, direction, hitUv, hitT))
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // 信頼度: 画面端フェード × 背面ヒット棄却(裏から刺さった見た目のスミア防止)。
    const float2 edge = min(hitUv, float2(1.0, 1.0) - hitUv);
    float confidence = saturate(min(edge.x, edge.y) / 0.07);
    // ラフネス上限はハードカットせずフェード(閾値をまたぐ材質でのポップ防止。信頼度は
    // EvaluateAmbientIbl の lerp 係数なので、下層のプローブ反射へ滑らかに引き継がれる)。
    confidence *= 1.0 - smoothstep(gSsr.maxRoughness * 0.8, gSsr.maxRoughness, roughness);
    const int2 hitPixel = int2(hitUv * float2(float(gSsr.width), float(gSsr.height)));
    const float3 hitNormal = LoadNormal(hitPixel);
    if (dot(hitNormal, rayDir) > 0.0)
    {
        confidence = 0.0;
    }

    // pdf は RGBA16F 格納 — VNDF pdf のピーク ≈ 1/(4π α²) は α=1e-3(roughness≈0.032)で
    // half 最大有限値 65504 を超えて +inf になり、resolve の重み(有限/inf=0)が全タップ 0 →
    // 低ラフネス帯だけ SSR が黒落ちする。half に収まる値でクランプする(重みの比だけが意味を
    // 持つので上限クランプは結果をほぼ変えない)。
    output[pixel] = float4(hitUv, min(pdf, 60000.0), confidence);
}

//----------------------------------------------------------------------
// 2. 近傍レイ再利用(spatial resolve)
//----------------------------------------------------------------------

// 近傍タップ(渦巻き 8 点)。半径はラフネスでスケール(ミラーはほぼ自分のレイだけ)。
static const float2 kResolveTaps[8] = {
    float2( 1.0,  0.0), float2( 0.7,  0.7), float2( 0.0,  1.0), float2(-0.7,  0.7),
    float2(-1.0,  0.0), float2(-0.7, -0.7), float2( 0.0, -1.0), float2( 0.7, -0.7),
};

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrResolve(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.resolvedUav;
    Texture2D<float4> intersect = (DescriptorHandle<Texture2D<float4>>)gSsr.intersectSrv;
    Texture2D<float4> prevColor = (DescriptorHandle<Texture2D<float4>>)gSsr.prevColorSrv;

    const float depth = LoadDepth(pixel);
    const float roughness = LoadRoughness(pixel);
    if (depth <= 0.0 || roughness > gSsr.maxRoughness)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const float2 uv = (float2(pixel) + 0.5) / screenSize;
    const float3 worldPos = ReconstructWorld(uv, depth);
    const float3 normal = LoadNormal(pixel);
    const float3 view = normalize(gSsr.cameraPos - worldPos);
    const float alpha = max(roughness * roughness, 1.0e-3);
    const float nov = saturate(dot(normal, view));

    // タップ半径: ラフネスに比例(ミラーは実質自タップのみ)。ノイズで回転しバンディングを散らす。
    const float tapRadius = roughness * 14.0;
    const float rotation = InterleavedNoise(float2(pixel), (gSsr.frameIndex * 7 + 3) % 64) * 2.0 * PI;
    const float cosR = cos(rotation);
    const float sinR = sin(rotation);

    float3 colorSum = float3(0.0, 0.0, 0.0);
    float weightSum = 0.0;
    float confidenceSum = 0.0;
    uint tapCount = 0;

    for (uint tapIndex = 0; tapIndex < 9; ++tapIndex)
    {
        int2 tapPixel = pixel;
        if (tapIndex > 0)
        {
            const float2 offset = kResolveTaps[tapIndex - 1];
            const float2 rotated = float2(offset.x * cosR - offset.y * sinR, offset.x * sinR + offset.y * cosR);
            tapPixel = pixel + int2(rotated * tapRadius);
        }
        if (any(tapPixel < int2(0, 0)) || any(tapPixel >= int2(screenSize)))
        {
            continue;
        }
        const float4 ray = intersect.Load(int3(tapPixel, 0));
        ++tapCount;
        confidenceSum += ray.w;
        if (ray.w <= 0.0)
        {
            continue;
        }

        // 交点の world を復元し、**このピクセルの** BRDF で重み付け(D_local / pdf_neighbor)。
        // prevViewProj(unjittered)へ再投影するので unjittered 空間で復元する。
        const float hitDepth = LoadDepth(int2(ray.xy * screenSize));
        const float3 hitWorld = ReconstructWorldUnjittered(ray.xy, max(hitDepth, 1.0e-7));
        const float3 lightDir = normalize(hitWorld - worldPos);
        const float3 halfDir = normalize(lightDir + view);
        const float noh = saturate(dot(normal, halfDir));
        const float weight = GgxD(noh, alpha) / max(ray.z, 1.0e-4);

        // 交点色 = 前フレーム HDR を交点の再投影位置で引く(1 フレーム遅れの標準トリック)。
        const float4 prevClip = mul(gSsr.prevViewProj, float4(hitWorld, 1.0));
        if (prevClip.w <= 1.0e-4)
        {
            continue;
        }
        const float2 prevNdc = prevClip.xy / prevClip.w;
        const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
        if (any(prevUv < float2(0.0, 0.0)) || any(prevUv > float2(1.0, 1.0)))
        {
            continue;
        }
        const float3 hitColor = prevColor.SampleLevel(gSsrLinearClamp, prevUv, 0).rgb;
        colorSum += hitColor * weight;
        weightSum += weight;
    }

    if (weightSum <= 1.0e-6 || tapCount == 0)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const float confidence = confidenceSum / float(tapCount);
    output[pixel] = float4(colorSum / weightSum, confidence);
}

//----------------------------------------------------------------------
// 3. テンポラル蓄積(サーフェス再投影 + 近傍クランプ。雲/TAA と同型)
//----------------------------------------------------------------------

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrTemporal(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.outputUav;
    Texture2D<float4> resolved = (DescriptorHandle<Texture2D<float4>>)gSsr.resolvedSrv;
    Texture2D<float4> history = (DescriptorHandle<Texture2D<float4>>)gSsr.historySrv;

    const float4 current = resolved.Load(int3(pixel, 0));
    const float depth = LoadDepth(pixel);
    if (gSsr.historyValid == 0 || depth <= 0.0)
    {
        output[pixel] = current;
        return;
    }

    // サーフェス再投影(反射面自身の動き。映り込み内容の動きまでは追わない = 標準の妥協点)。
    // prevViewProj(unjittered)と揃えるため unjittered 空間で復元する。
    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const float2 uv = (float2(pixel) + 0.5) / screenSize;
    const float3 worldPos = ReconstructWorldUnjittered(uv, depth);
    const float4 prevClip = mul(gSsr.prevViewProj, float4(worldPos, 1.0));
    if (prevClip.w <= 1.0e-4)
    {
        output[pixel] = current;
        return;
    }
    const float2 prevNdc = prevClip.xy / prevClip.w;
    const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    if (any(prevUv < float2(0.0, 0.0)) || any(prevUv > float2(1.0, 1.0)))
    {
        output[pixel] = current;
        return;
    }

    // 3×3 近傍の min/max へ履歴をクランプ(ghosting 抑制)。
    float4 neighborMin = current;
    float4 neighborMax = current;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 samplePixel = clamp(pixel + int2(dx, dy), int2(0, 0), int2(screenSize) - 1);
            const float4 value = resolved.Load(int3(samplePixel, 0));
            neighborMin = min(neighborMin, value);
            neighborMax = max(neighborMax, value);
        }
    }
    const float4 historyValue = clamp(history.SampleLevel(gSsrLinearClamp, prevUv, 0), neighborMin, neighborMax);

    output[pixel] = lerp(current, historyValue, 0.9);
}

//----------------------------------------------------------------------
// 4. シーンカラー履歴コピー(フレーム末の最終 HDR → 次フレームの SSR 色ソース)
//----------------------------------------------------------------------

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrCopyColor(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gSsr.width, gSsr.height)))
    {
        return;
    }
    Texture2D<float4> source = (DescriptorHandle<Texture2D<float4>>)gSsr.sourceColorSrv;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsr.outputUav;
    output[pixel] = source.Load(int3(pixel, 0));
}
