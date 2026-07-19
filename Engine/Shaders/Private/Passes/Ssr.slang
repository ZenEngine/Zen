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

// パス定数(b2)。全エントリ共有の superset(SSAO 方式)。C++ は生成ミラーを充填する。
struct SsrConstants
{
    float4x4 viewProj;      // world → clip(ジッタ入り = 深度と同じ行列)
    float4x4 invViewProj;   // clip → world
    float4x4 prevViewProj;  // 前フレーム(unjittered 規約)

    float3 cameraPos;
    float nearPlane;

    uint width;             // 出力解像度(= G-Buffer 解像度)
    uint height;
    uint hzbWidth;          // Hi-Z mip0 の幅(= 深度の半分)
    uint hzbHeight;

    uint depthSrv;          // シーン深度(フル解像度・reverse-Z)
    uint normalSrv;         // G-Buffer 法線(RG16F oct)
    uint rmSrv;             // G-Buffer roughness/metallic
    uint hzbSrv;            // Hi-Z(R32F・Max 縮小・mip0 = 半解像度)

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
static const float kPi = 3.14159265;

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
// GGX VNDF サンプリング([Heitz 2018] 可視法線分布)
//----------------------------------------------------------------------

float3 SampleGgxVndf(float3 viewTangent, float alpha, float2 u)
{
    const float3 vh = normalize(float3(alpha * viewTangent.x, alpha * viewTangent.y, viewTangent.z));
    const float lenSq = vh.x * vh.x + vh.y * vh.y;
    const float3 t1 = lenSq > 0.0 ? float3(-vh.y, vh.x, 0.0) / sqrt(lenSq) : float3(1.0, 0.0, 0.0);
    const float3 t2 = cross(vh, t1);
    const float r = sqrt(u.x);
    const float phi = 2.0 * kPi * u.y;
    const float p1 = r * cos(phi);
    float p2 = r * sin(phi);
    const float s = 0.5 * (1.0 + vh.z);
    p2 = (1.0 - s) * sqrt(max(0.0, 1.0 - p1 * p1)) + s * p2;
    const float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
    return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0, nh.z)));
}

float GgxD(float noh, float alpha)
{
    const float a2 = alpha * alpha;
    const float d = noh * noh * (a2 - 1.0) + 1.0;
    return a2 / max(kPi * d * d, 1.0e-7);
}

float GgxG1(float nov, float alpha)
{
    const float a2 = alpha * alpha;
    return 2.0 * nov / max(nov + sqrt(a2 + (1.0 - a2) * nov * nov), 1.0e-7);
}

/** VNDF サンプルの L 方向 pdf = D·G1 / (4·NoV)。 */
float VndfPdf(float noh, float nov, float alpha)
{
    return GgxD(noh, alpha) * GgxG1(nov, alpha) / max(4.0 * nov, 1.0e-7);
}

/** 法線から接空間基底を作る(枝なしの標準形)。 */
void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    const float sign_ = n.z >= 0.0 ? 1.0 : -1.0;
    const float a = -1.0 / (sign_ + n.z);
    t = float3(1.0 + sign_ * n.x * n.x * a, sign_ * n.x * n.y * a, -sign_ * n.x);
    b = float3(n.x * n.y * a, sign_ + n.y * n.y * a, -n.y);
}

//----------------------------------------------------------------------
// Hi-Z トレース
//----------------------------------------------------------------------

float LoadHzb(int2 cell, uint mip)
{
    Texture2D<float> hzb = (DescriptorHandle<Texture2D<float>>)gSsr.hzbSrv;
    return hzb.Load(int3(cell, int(mip)));
}

/** position が属するセル(cellCount 分割)の境界を出る t(DDA)。origin+direction·t のセグメント基準。 */
float CellExitT(float3 origin, float3 direction, float2 crossOffset, float tMax,
    float2 position, float2 cellCount, float currentT)
{
    const float2 cell = floor(position * cellCount);
    const float2 edge = (cell + crossOffset) / cellCount;
    float exitT = tMax;
    if (abs(direction.x) > 1.0e-7)
    {
        exitT = min(exitT, (edge.x - origin.x) / direction.x);
    }
    if (abs(direction.y) > 1.0e-7)
    {
        exitT = min(exitT, (edge.y - origin.y) / direction.y);
    }
    return max(exitT, currentT) + 1.0e-5; // 境界を確実に越える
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
        const float2 cellCount = hzbSize / exp2(float(mip));
        const int2 cell = int2(floor(pos.xy * cellCount));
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

        // mip0: フル解像度深度で厚み判定(Hi-Z mip0 は半解像度なので最終判定は実深度で)。
        const int2 pixel = int2(pos.xy * float2(float(gSsr.width), float(gSsr.height)));
        const float surface = LoadDepth(pixel);
        const float rayLinear = LinearViewZ(pos.z);
        const float surfaceLinear = LinearViewZ(surface);
        if (surface > 0.0 && rayLinear >= surfaceLinear - 1.0e-4
            && rayLinear <= surfaceLinear + gSsr.thickness)
        {
            outHitUv = pos.xy;
            outHitT = t;
            return true;
        }
        // 薄い遮蔽物の背後へ抜けた(または半解像度セルの偽陽性)→ セルを跨いで続行。
        t = tExit;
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
    const int2 hitPixel = int2(hitUv * float2(float(gSsr.width), float(gSsr.height)));
    const float3 hitNormal = LoadNormal(hitPixel);
    if (dot(hitNormal, rayDir) > 0.0)
    {
        confidence = 0.0;
    }

    output[pixel] = float4(hitUv, pdf, confidence);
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
    const float rotation = InterleavedNoise(float2(pixel), (gSsr.frameIndex * 7 + 3) % 64) * 2.0 * kPi;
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
        const float hitDepth = LoadDepth(int2(ray.xy * screenSize));
        const float3 hitWorld = ReconstructWorld(ray.xy, max(hitDepth, 1.0e-7));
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
    const float2 screenSize = float2(float(gSsr.width), float(gSsr.height));
    const float2 uv = (float2(pixel) + 0.5) / screenSize;
    const float3 worldPos = ReconstructWorld(uv, depth);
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
