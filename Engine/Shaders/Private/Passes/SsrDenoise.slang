// SSR の denoiser(反射用。Docs/Design/RenderPipeline.md §2-1-m)。r.SSR.Denoiser 1 のとき、Ssr.slang のトレースが書いたヒットレコード
// {色, 信頼度} / {交点の world, pdf} を入力に、3 つの CS で雑音を取る:
//   1. CsSsrDenoiseReproject : 前フレームの履歴を「反射面の動き」か「交点(鏡面の視差)の動き」の良い方で再投影し、ディスオクルージョンの重み・
//                              分散・標本数を更新する。8×8 ごとの平均放射輝度(輝度の重み付き)も作る。
//   2. CsSsrDenoisePrefilter : 16×16 の近傍(groupshared)から法線・深度・放射輝度の差で重みを付けた 15 タップの空間フィルタ(Halton(2,3))。
//                              分散が大きい画素ほど広く混ぜる。
//   3. CsSsrDenoiseResolveTemporal : 近傍の平均と分散で履歴を箱にクリップし、標本数で決めた速度で蓄積する。出力 = ライティングが読む term
//                              (rgb = 放射輝度, a = 信頼度)と、次フレームの履歴(分散・標本数・法線・粗さ・深度)。
// 信頼度(a)は放射輝度と同じ重みで一緒に濾す(Zen の合成 = EvaluateAmbientIbl の信頼度 lerp で、外れはプローブ層へ落ちる)。
//
// @thirdparty Begin - FidelityFX-SDK
// 以下の 3 つの CS の構成と重みの式・定数は AMD FidelityFX SDK v1.1.4 の反射 denoiser
// (sdk/include/FidelityFX/gpu/denoiser/ffx_denoiser_reflections_{common,reproject,prefilter,resolve_temporal,config}.h)を Slang へ移したもの。
// Zen 側の変更: bindless の index で資源を引く・再投影は Zen の velocity と prevViewProj の使い分け(PreviousUv)・信頼度を一緒に濾す・
// 履歴の法線は xyz のまま持つ(oct でない。線形補間のため)・タイル一覧でなく全画面を回す(分類は Ssr.slang 側)。
// Copyright (C) 2024 Advanced Micro Devices, Inc.  License: MIT(全文は同じフォルダの FidelityFX-SDK.tps)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files(the "Software"),
// to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense,
// and /or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions :
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.

import ZnShaders.Core.Normal; // OctDecode(G-Buffer 法線)

// パス定数(b2)。3 つの CS で共有の superset。C++ は生成ミラーを充填する。
struct SsrDenoiseConstants
{
    float4x4 invViewProjUnjittered; // 現フレーム unjittered clip → world(prevViewProj への再投影用)
    float4x4 prevViewProj;          // 前フレーム(unjittered 規約)

    float3 cameraPos;
    float nearPlane;

    uint width;
    uint height;
    uint avgWidth;                  // 平均放射輝度の幅 = ceil(width / 8)
    uint avgHeight;

    uint depthSrv;                  // シーン深度(reverse-Z・フル解像度)
    uint normalSrv;                 // G-Buffer 法線(RG16F oct)
    uint rmSrv;                     // G-Buffer roughness / metallic
    uint velocitySrv;               // Velocity(RG16F・UV 差 cur−prev。無効 = カメラ再投影のみ)

    uint radianceSrv;               // トレースのヒットレコード {色, 信頼度}(RGBA16F)
    uint hitWorldSrv;               // ヒットレコード {交点の world, pdf}(RGBA32F。レイの長さの復元に使う)
    uint historyRadianceSrv;        // 前フレームの term(rgb, 信頼度)
    uint historyMomentsSrv;         // 前フレームの {分散, 標本数}(RG16F)

    uint historySurfaceSrv;         // 前フレームの {法線 xyz, 粗さ}(RGBA16F)
    uint historyDepthSrv;           // 前フレームの深度(R32F)
    uint reprojectedUav;            // 1 の出力: 再投影した履歴(rgb, 信頼度)
    uint momentsUav;                // 1 の出力: {分散, 標本数}(RG16F)

    uint avgRadianceUav;            // 1 の出力: 8×8 ごとの平均放射輝度(RGBA16F)
    uint reprojectedSrv;            // 3 の入力
    uint momentsSrv;                // 2・3 の入力(1 の出力)
    uint avgRadianceSrv;            // 2・3 の入力

    uint prefilteredUav;            // 2 の出力: 空間フィルタ後(rgb, 信頼度)
    uint prefilteredMomentsUav;     // 2 の出力: {分散, 標本数(そのまま)}
    uint prefilteredSrv;            // 3 の入力
    uint prefilteredMomentsSrv;     // 3 の入力

    uint outputUav;                 // 3 の出力: term(= 履歴 cur)
    uint outMomentsUav;             // 3 の出力: 次フレームの {分散, 標本数}
    uint outSurfaceUav;             // 3 の出力: 次フレームの {法線, 粗さ}
    uint outDepthUav;               // 3 の出力: 次フレームの深度

    uint historyValid;              // 0 = 履歴なし(初回 / リサイズ)
    float roughnessThreshold;       // これ以上の粗さは SSR なし(= r.SSR.MaxRoughness)
    float temporalStability;        // 履歴のクリップ幅の係数(FFX の temporalStabilityFactor。既定 0.7)
    uint maxSamples;                // 標本数の上限(FFX は 32)

    uint tileListSrv;               // 分類が作った denoiser のタイル一覧(uint: x | y << 16)。1・2 は DispatchIndirect でこの一覧の分だけ回る
    uint tileFlagsSrv;              // 8×8 ごとの旗(R8_Uint。0 のタイルは 1・2 が書いていない = 読まない)
    uint _padDenoise0;
    uint _padDenoise1;
};
ConstantBuffer<SsrDenoiseConstants> gSsrDenoise : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp。
SamplerState gSsrDenoiseLinearClamp : register(s2);

static const uint kInvalidIndex = 0xFFFFFFFF;

// 定数(ffx_denoiser_reflections_config.h の値そのまま)。
static const float kGaussianK = 3.0;
static const float kRadianceWeightBias = 0.6;
static const float kRadianceWeightVarianceK = 0.1;
static const float kAvgRadianceLuminanceWeight = 0.3;
static const float kPrefilterVarianceWeight = 4.4;
static const float kReprojectSurfaceDiscardVarianceWeight = 1.5;
static const float kPrefilterVarianceBias = 0.1;
static const float kPrefilterNormalSigma = 512.0;
static const float kPrefilterDepthSigma = 4.0;
static const float kDisocclusionNormalWeight = 1.4;
static const float kDisocclusionDepthWeight = 1.0;
static const float kDisocclusionThreshold = 0.9;
static const float kReprojectionNormalSimilarityThreshold = 0.9999;
static const int kLocalNeighborhoodRadius = 4;
static const float kRadianceThreshold = 0.0001;

float SamplesForRoughness(float roughness)
{
    return 1.0 - exp(-roughness * 100.0);
}

//----------------------------------------------------------------------
// 入力の読み
//----------------------------------------------------------------------

float LoadDepth(int2 pixel)
{
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gSsrDenoise.depthSrv;
    return depthTex.Load(int3(pixel, 0));
}

float3 LoadNormal(int2 pixel)
{
    Texture2D<float2> normalTex = (DescriptorHandle<Texture2D<float2>>)gSsrDenoise.normalSrv;
    return OctDecode(normalTex.Load(int3(pixel, 0)).xy);
}

float LoadRoughness(int2 pixel)
{
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.rmSrv;
    return rmTex.Load(int3(pixel, 0)).x;
}

/** この画素のタイル(8×8)が denoiser の対象か(分類の旗)。対象外のタイルは 1・2 の出力が未定義なので読まない。 */
bool TileActive(int2 pixel)
{
    Texture2D<uint> flags = (DescriptorHandle<Texture2D<uint>>)gSsrDenoise.tileFlagsSrv;
    return flags.Load(int3(pixel / 8, 0)) != 0u;
}

/** タイル一覧 → このグループの画素(左上)。1・2 のエントリの DispatchIndirect(グループ X = タイルの通し番号)。 */
int2 TileOrigin(uint groupIndex)
{
    ByteAddressBuffer tiles = (DescriptorHandle<ByteAddressBuffer>)gSsrDenoise.tileListSrv;
    const uint packed = tiles.Load(groupIndex * 4);
    return int2(int(packed & 0xFFFFu), int(packed >> 16)) * 8;
}

/** 放射輝度の入力(1 = トレースのヒットレコード {色, 信頼度}・3 = 空間フィルタの出力)。画面外・対象外のタイルは 0。 */
float4 LoadRadiance(int2 pixel)
{
    if (any(pixel < int2(0, 0)) || any(pixel >= int2(int(gSsrDenoise.width), int(gSsrDenoise.height))) || !TileActive(pixel))
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.radianceSrv;
    return tex.Load(int3(pixel, 0));
}

float2 ScreenSize()
{
    return float2(float(gSsrDenoise.width), float(gSsrDenoise.height));
}

/** reverse-Z 無限遠: 深度 → view 距離(線形化)。 */
float LinearViewZ(float depth)
{
    return gSsrDenoise.nearPlane / max(depth, 1.0e-7);
}

float3 ReconstructWorldUnjittered(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 world = mul(gSsrDenoise.invViewProjUnjittered, float4(ndc, depth, 1.0));
    return world.xyz / world.w;
}

/** world → 前フレームの uv(範囲外・カメラ背後は (2,2))。 */
float2 ProjectToPreviousUv(float3 world)
{
    const float4 prevClip = mul(gSsrDenoise.prevViewProj, float4(world, 1.0));
    if (prevClip.w <= 1.0e-4)
    {
        return float2(2.0, 2.0);
    }
    const float2 prevNdc = prevClip.xy / prevClip.w;
    return float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
}

/** 反射面の前フレーム uv(Ssr.slang の PreviousUv と同じ使い分け: 動体は velocity、静止物はカメラ再投影)。 */
float2 SurfacePreviousUv(int2 pixel, float2 uv, float depth)
{
    if (gSsrDenoise.velocitySrv != kInvalidIndex)
    {
        Texture2D<float2> velocityTex = (DescriptorHandle<Texture2D<float2>>)gSsrDenoise.velocitySrv;
        const float2 velocity = velocityTex.Load(int3(pixel, 0));
        if (any(velocity != 0.0))
        {
            return uv - velocity;
        }
    }
    return ProjectToPreviousUv(ReconstructWorldUnjittered(uv, depth));
}

/**
* 交点の視差を考えた前フレーム uv: 反射面までの距離 + レイの長さぶん、視線を面の向こうへ「突き抜けた」点を前フレームへ再投影する
* (鏡面では映り込みの中身がこの点の動きで動く)。
*/
float2 HitPreviousUv(float2 uv, float depth, float rayLength)
{
    const float3 world = ReconstructWorldUnjittered(uv, depth);
    const float3 toSurface = world - gSsrDenoise.cameraPos;
    const float surfaceDistance = max(length(toSurface), 1.0e-4);
    const float3 fakeHit = gSsrDenoise.cameraPos + toSurface * ((surfaceDistance + rayLength) / surfaceDistance);
    return ProjectToPreviousUv(fakeHit);
}

/** この画素のレイの長さ(交点の world と面の距離)。外れ・色なしは 0。 */
float LoadRayLength(int2 pixel, float2 uv, float depth)
{
    Texture2D<float4> hitWorldTex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.hitWorldSrv;
    const float4 hit = hitWorldTex.Load(int3(pixel, 0));
    if (hit.w <= 0.0)
    {
        return 0.0;
    }
    return length(hit.xyz - ReconstructWorldUnjittered(uv, depth));
}

float Luminance(float3 color)
{
    return max(dot(color, float3(0.299, 0.587, 0.114)), 0.001);
}

float ComputeTemporalVariance(float3 historyRadiance, float3 radiance)
{
    const float historyLuminance = Luminance(historyRadiance);
    const float luminance = Luminance(radiance);
    const float diff = abs(historyLuminance - luminance) / max(max(historyLuminance, luminance), 0.5);
    return diff * diff;
}

/** 履歴の箱へのクリップ(Playdead の TAA の式。箱の中心へ向かって切る)。 */
float3 ClipAabb(float3 aabbMin, float3 aabbMax, float3 prevSample)
{
    const float3 center = 0.5 * (aabbMax + aabbMin);
    const float3 extent = 0.5 * (aabbMax - aabbMin) + 0.001;
    const float3 colorVector = prevSample - center;
    const float3 unit = abs(colorVector / extent);
    const float maxUnit = max(max(unit.x, unit.y), unit.z);
    return maxUnit > 1.0 ? center + colorVector / maxUnit : prevSample;
}

float LocalNeighborhoodKernelWeight(float i)
{
    const float radius = float(kLocalNeighborhoodRadius) + 1.0;
    return exp(-kGaussianK * (i * i) / (radius * radius));
}

//----------------------------------------------------------------------
// 履歴の読み(前フレーム)
//----------------------------------------------------------------------

float4 SampleRadianceHistory(float2 uv)
{
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.historyRadianceSrv;
    return tex.SampleLevel(gSsrDenoiseLinearClamp, uv, 0.0);
}

float4 LoadRadianceHistory(int2 pixel)
{
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.historyRadianceSrv;
    return tex.Load(int3(clamp(pixel, int2(0, 0), int2(ScreenSize()) - 1), 0));
}

float2 SampleMomentsHistory(float2 uv)
{
    Texture2D<float2> tex = (DescriptorHandle<Texture2D<float2>>)gSsrDenoise.historyMomentsSrv;
    return tex.SampleLevel(gSsrDenoiseLinearClamp, uv, 0.0);
}

float4 SampleSurfaceHistory(float2 uv)
{
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.historySurfaceSrv;
    return tex.SampleLevel(gSsrDenoiseLinearClamp, uv, 0.0);
}

float4 LoadSurfaceHistory(int2 pixel)
{
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.historySurfaceSrv;
    return tex.Load(int3(clamp(pixel, int2(0, 0), int2(ScreenSize()) - 1), 0));
}

float SampleDepthHistory(float2 uv)
{
    Texture2D<float> tex = (DescriptorHandle<Texture2D<float>>)gSsrDenoise.historyDepthSrv;
    return tex.SampleLevel(gSsrDenoiseLinearClamp, uv, 0.0);
}

float LoadDepthHistory(int2 pixel)
{
    Texture2D<float> tex = (DescriptorHandle<Texture2D<float>>)gSsrDenoise.historyDepthSrv;
    return tex.Load(int3(clamp(pixel, int2(0, 0), int2(ScreenSize()) - 1), 0));
}

float3 SampleNormalHistory(float2 uv)
{
    const float3 n = SampleSurfaceHistory(uv).xyz;
    return normalize(dot(n, n) > 1.0e-6 ? n : float3(0.0, 1.0, 0.0));
}

/** 8×8 の平均放射輝度の双線形(手計算: 対象外のタイルのテクセルは 1 が書いていないので重みから外す)。 */
float3 SampleAverageRadiance(float2 uv8)
{
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.avgRadianceSrv;
    Texture2D<uint> flags = (DescriptorHandle<Texture2D<uint>>)gSsrDenoise.tileFlagsSrv;
    const int2 size = int2(int(gSsrDenoise.avgWidth), int(gSsrDenoise.avgHeight));
    const float2 texel = uv8 * float2(size) - 0.5;
    const int2 base = int2(floor(texel));
    const float2 f = frac(texel);
    const float bilinear[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
    const int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
    float3 sum = float3(0.0, 0.0, 0.0);
    float weightSum = 0.0;
    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        const int2 t = clamp(base + offsets[k], int2(0, 0), size - 1);
        const float w = bilinear[k] * (flags.Load(int3(t, 0)) != 0u ? 1.0 : 0.0);
        sum += tex.Load(int3(t, 0)).rgb * w;
        weightSum += w;
    }
    return weightSum > 1.0e-6 ? sum / weightSum : float3(0.0, 0.0, 0.0);
}

/** 平均放射輝度の uv(8×8 の格子。幅を 8 の倍数に切り上げた画面の uv)。 */
float2 AverageUv(int2 pixel)
{
    return (float2(pixel) + 0.5) / (float2(float(gSsrDenoise.avgWidth), float(gSsrDenoise.avgHeight)) * 8.0);
}

float GetDisocclusionFactor(float3 normal, float3 historyNormal, float linearDepth, float historyLinearDepth)
{
    return exp(-abs(1.0 - max(0.0, dot(normal, historyNormal))) * kDisocclusionNormalWeight)
        * exp(-abs(historyLinearDepth - linearDepth) / linearDepth * kDisocclusionDepthWeight);
}

//----------------------------------------------------------------------
// groupshared(16×16 = 8×8 + 周囲 4 画素)
//----------------------------------------------------------------------

groupshared uint gShared0[16][16];
groupshared uint gShared1[16][16];
groupshared uint gShared2[16][16];
groupshared uint gShared3[16][16];
groupshared float gSharedDepth[16][16];

uint PackHalf2(float2 v)
{
    return f32tof16(v.x) | (f32tof16(v.y) << 16);
}

float2 UnpackHalf2(uint a)
{
    return float2(f16tof32(a & 0xFFFFu), f16tof32(a >> 16));
}

void StoreSharedRadiance(int2 idx, float4 radiance)
{
    gShared0[idx.y][idx.x] = PackHalf2(radiance.xy);
    gShared1[idx.y][idx.x] = PackHalf2(radiance.zw);
}

float4 LoadSharedRadiance(int2 idx)
{
    return float4(UnpackHalf2(gShared0[idx.y][idx.x]), UnpackHalf2(gShared1[idx.y][idx.x]));
}

/** 16×16 の領域(dispatch の 8×8 の左上から −4)を 4 ブロックで読んで groupshared へ(放射輝度 + 信頼度)。 */
void InitializeSharedRadiance(int2 dispatchThreadId, int2 groupThreadId)
{
    const int2 offsets[4] = { int2(0, 0), int2(8, 0), int2(0, 8), int2(8, 8) };
    const int2 origin = dispatchThreadId - 4;
    float4 values[4];
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        values[i] = LoadRadiance(origin + offsets[i]);
    }
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        StoreSharedRadiance(groupThreadId + offsets[j], values[j]);
    }
}

struct Moments
{
    float3 mean;
    float3 variance;
};

/**
* 9×9 のガウス重みの近傍の平均と分散(groupshared の中心 = groupThreadId + 4)。
* Zen の変更: FFX はミスを環境マップで埋めるので全画素に放射輝度があるが、Zen のミスは {0, 信頼度 0}(合成でプローブ / 空へ落ちる)。
* 黒を混ぜると平均・クリップの箱が暗側へ寄るので、信頼度を重みに掛けてミスを「標本なし」として扱う(以下の平均・空間フィルタ・テンポラルも同じ)。
*/
Moments EstimateLocalNeighborhood(int2 sharedCenter)
{
    Moments estimate;
    estimate.mean = float3(0.0, 0.0, 0.0);
    estimate.variance = float3(0.0, 0.0, 0.0);
    float accumulatedWeight = 0.0;
    for (int j = -kLocalNeighborhoodRadius; j <= kLocalNeighborhoodRadius; ++j)
    {
        for (int i = -kLocalNeighborhoodRadius; i <= kLocalNeighborhoodRadius; ++i)
        {
            const float4 radiance = LoadSharedRadiance(sharedCenter + int2(i, j));
            const float weight = LocalNeighborhoodKernelWeight(float(i)) * LocalNeighborhoodKernelWeight(float(j)) * saturate(radiance.a);
            accumulatedWeight += weight;
            estimate.mean += radiance.rgb * weight;
            estimate.variance += radiance.rgb * radiance.rgb * weight;
        }
    }
    if (accumulatedWeight > 1.0e-6)
    {
        estimate.mean /= accumulatedWeight;
        estimate.variance /= accumulatedWeight;
        estimate.variance = abs(estimate.variance - estimate.mean * estimate.mean);
    }
    return estimate;
}

/** 信頼度を重みにした 2 標本の混合(rgb は信頼度で前乗算して混ぜ、最後に戻す)。 */
float4 MixByConfidence(float4 a, float4 b, float t)
{
    const float alpha = lerp(a.a, b.a, t);
    const float3 premultiplied = lerp(a.rgb * a.a, b.rgb * b.a, t);
    return float4(alpha > 1.0e-6 ? premultiplied / alpha : float3(0.0, 0.0, 0.0), alpha);
}

//----------------------------------------------------------------------
// 1. 再投影
//----------------------------------------------------------------------

/**
* 履歴の再投影先を選ぶ: 鏡面の視差の候補(交点の再投影)が法線・粗さで局所と合えばそれ、合わなければ反射面の再投影(近傍の平均から
* 遠すぎれば棄却)。ディスオクルージョンの重みが低ければ周囲 1 画素を探し、それでも低ければ 2×2 の重みつき補間で漏れを抑える。
*/
void PickReprojection(int2 pixel, int2 sharedCenter, float roughness, float rayLength,
    out float disocclusionFactor, out float2 reprojectionUv, out float4 reprojection)
{
    disocclusionFactor = 0.0;
    reprojectionUv = float2(2.0, 2.0);
    reprojection = float4(0.0, 0.0, 0.0, 0.0);

    const Moments local = EstimateLocalNeighborhood(sharedCenter);
    const float2 uv = (float2(pixel) + 0.5) / ScreenSize();
    const float depth = LoadDepth(pixel);
    const float3 normal = LoadNormal(pixel);
    float3 historyNormal;
    float historyLinearDepth;
    {
        const float2 surfaceUv = SurfacePreviousUv(pixel, uv, depth);
        const float2 hitUv = HitPreviousUv(uv, depth, rayLength);
        const float3 surfaceNormal = SampleNormalHistory(surfaceUv);
        const float3 hitNormal = SampleNormalHistory(hitUv);
        const float4 surfaceHistory = SampleRadianceHistory(surfaceUv);
        const float4 hitHistory = SampleRadianceHistory(hitUv);
        const float hitNormalSimilarity = dot(hitNormal, normal);
        const float surfaceNormalSimilarity = dot(surfaceNormal, normal);
        const float hitRoughness = SampleSurfaceHistory(hitUv).w;
        const float surfaceRoughness = SampleSurfaceHistory(surfaceUv).w;
        if (hitNormalSimilarity > kReprojectionNormalSimilarityThreshold
            && hitNormalSimilarity + 1.0e-3 > surfaceNormalSimilarity
            && abs(hitRoughness - roughness) < abs(surfaceRoughness - roughness) + 1.0e-3)
        {
            historyNormal = hitNormal;
            historyLinearDepth = LinearViewZ(SampleDepthHistory(hitUv));
            reprojectionUv = hitUv;
            reprojection = hitHistory;
        }
        else
        {
            const float3 d = surfaceHistory.rgb - local.mean;
            if (dot(d, d) < kReprojectSurfaceDiscardVarianceWeight * length(local.variance))
            {
                historyNormal = surfaceNormal;
                historyLinearDepth = LinearViewZ(SampleDepthHistory(surfaceUv));
                reprojectionUv = surfaceUv;
                reprojection = surfaceHistory;
            }
            else
            {
                disocclusionFactor = 0.0;
                return;
            }
        }
    }
    const float linearDepth = LinearViewZ(depth);
    disocclusionFactor = GetDisocclusionFactor(normal, historyNormal, linearDepth, historyLinearDepth);
    if (disocclusionFactor > kDisocclusionThreshold)
    {
        return;
    }

    // 近傍 1 画素の探索(ディスオクルージョンの重みが一番高い所へ)。
    {
        const float2 dudv = 1.0 / ScreenSize();
        float2 closestUv = reprojectionUv;
        for (int y = -1; y <= 1; ++y)
        {
            for (int x = -1; x <= 1; ++x)
            {
                const float2 candidateUv = reprojectionUv + float2(float(x), float(y)) * dudv;
                const float weight = GetDisocclusionFactor(normal, SampleNormalHistory(candidateUv), linearDepth, LinearViewZ(SampleDepthHistory(candidateUv)));
                if (weight > disocclusionFactor)
                {
                    disocclusionFactor = weight;
                    closestUv = candidateUv;
                }
            }
        }
        reprojectionUv = closestUv;
        reprojection = SampleRadianceHistory(reprojectionUv);
    }

    // まだ低ければ 2×2 の補間の重みを遮蔽で落として組み直す(動く縁の漏れを抑える稀な経路)。
    if (disocclusionFactor < kDisocclusionThreshold)
    {
        const float2 texel = ScreenSize() * reprojectionUv - 0.5;
        const float2 f = frac(texel + 1.0e-5);
        const int2 base = int2(floor(texel));
        float4 samples[4];
        float3 normals[4];
        float depths[4];
        float w[4];
        const int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
        const float bilinear[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
        float wsum = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            samples[k] = LoadRadianceHistory(base + offsets[k]);
            const float4 surface = LoadSurfaceHistory(base + offsets[k]);
            normals[k] = normalize(dot(surface.xyz, surface.xyz) > 1.0e-6 ? surface.xyz : float3(0.0, 1.0, 0.0));
            depths[k] = LinearViewZ(LoadDepthHistory(base + offsets[k]));
            w[k] = (GetDisocclusionFactor(normal, normals[k], linearDepth, depths[k]) > kDisocclusionThreshold * 0.5 ? 1.0 : 0.0) * bilinear[k];
            wsum += w[k];
        }
        wsum = max(wsum, 1.0e-3);
        float4 mixed = float4(0.0, 0.0, 0.0, 0.0);
        float3 mixedNormal = float3(0.0, 0.0, 0.0);
        float mixedDepth = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            const float weight = w[k] / wsum;
            mixed += samples[k] * weight;
            mixedNormal += normals[k] * weight;
            mixedDepth += depths[k] * weight;
        }
        reprojection = mixed;
        disocclusionFactor = GetDisocclusionFactor(normal, mixedNormal, linearDepth, mixedDepth);
    }
    disocclusionFactor = disocclusionFactor < kDisocclusionThreshold ? 0.0 : disocclusionFactor;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrDenoiseReproject(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const int2 localId = int2(groupThreadId.xy);
    const int2 pixel = TileOrigin(groupId.x) + localId; // タイル一覧の DispatchIndirect
    InitializeSharedRadiance(pixel, localId);
    GroupMemoryBarrierWithGroupSync();
    const int2 sharedCenter = localId + 4;

    RWTexture2D<float4> reprojectedOut = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.reprojectedUav;
    RWTexture2D<float2> momentsOut = (DescriptorHandle<RWTexture2D<float2>>)gSsrDenoise.momentsUav;

    const bool inside = all(pixel < int2(ScreenSize()));
    float4 radiance = LoadSharedRadiance(sharedCenter);
    float4 reprojected = float4(0.0, 0.0, 0.0, 0.0);
    float variance = 1.0;
    float numSamples = 1.0;
    const float roughness = inside ? LoadRoughness(pixel) : 1.0;
    const float depth = inside ? LoadDepth(pixel) : 0.0;
    if (inside && depth > 0.0 && roughness < gSsrDenoise.roughnessThreshold && gSsrDenoise.historyValid != 0)
    {
        const float2 uv = (float2(pixel) + 0.5) / ScreenSize();
        const float rayLength = LoadRayLength(pixel, uv, depth);
        float disocclusionFactor;
        float2 reprojectionUv;
        float4 reprojection;
        PickReprojection(pixel, sharedCenter, roughness, rayLength, disocclusionFactor, reprojectionUv, reprojection);
        if (all(reprojectionUv > float2(0.0, 0.0)) && all(reprojectionUv < float2(1.0, 1.0)) && disocclusionFactor >= kDisocclusionThreshold)
        {
            const float2 prevMoments = SampleMomentsHistory(reprojectionUv);
            const float sMaxSamples = max(8.0, float(gSsrDenoise.maxSamples) * SamplesForRoughness(roughness));
            numSamples = min(sMaxSamples, prevMoments.y * disocclusionFactor + 1.0);
            // 今フレームがミス(信頼度 0)なら輝度の差は情報を持たないので履歴の分散を引き継ぐ。
            const float newVariance = radiance.a > 0.0 ? ComputeTemporalVariance(radiance.rgb, reprojection.rgb) : prevMoments.x;
            variance = lerp(newVariance, prevMoments.x, 1.0 / numSamples);
            reprojected = reprojection;
            // 平均放射輝度の計算に履歴を 3 割混ぜる(FFX と同じ。信頼度で前乗算して混ぜる)。
            radiance = MixByConfidence(radiance, reprojection, 0.3);
        }
    }
    if (inside)
    {
        reprojectedOut[pixel] = reprojected;
        momentsOut[pixel] = float2(variance, numSamples);
    }

    // 8×8 → 1 の平均放射輝度(輝度で重みを落として火花を抑える。ミスは信頼度 0 で除外)。
    float weight = max(exp(-Luminance(radiance.rgb) * kAvgRadianceLuminanceWeight), 1.0e-2) * saturate(radiance.a);
    float3 weighted = radiance.rgb * weight;
    if (!inside || any(isinf(radiance.rgb)) || any(isnan(radiance.rgb)) || weight > 1.0e3)
    {
        weighted = float3(0.0, 0.0, 0.0);
        weight = 0.0;
    }
    GroupMemoryBarrierWithGroupSync(); // 近傍の読みが終わってから groupshared を縮約に使い回す
    StoreSharedRadiance(localId, float4(weighted, weight));
    GroupMemoryBarrierWithGroupSync();
    for (int step = 2; step <= 8; step *= 2)
    {
        const int ox = localId.x * step;
        const int oy = localId.y * step;
        const int ix = ox + step / 2;
        const int iy = oy + step / 2;
        if (ix < 8 && iy < 8)
        {
            const float4 sum = LoadSharedRadiance(int2(ox, oy)) + LoadSharedRadiance(int2(ox, iy))
                + LoadSharedRadiance(int2(ix, oy)) + LoadSharedRadiance(int2(ix, iy));
            StoreSharedRadiance(int2(ox, oy), sum);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (all(localId == int2(0, 0)))
    {
        const float4 sum = LoadSharedRadiance(int2(0, 0));
        RWTexture2D<float4> avgOut = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.avgRadianceUav;
        avgOut[pixel / 8] = float4(sum.rgb / max(sum.w, 1.0e-3), 1.0);
    }
}

//----------------------------------------------------------------------
// 2. 空間フィルタ(prefilter)
//----------------------------------------------------------------------

struct NeighborhoodSample
{
    float4 radiance; // rgb + 信頼度
    float variance;
    float3 normal;
    float depth;     // 線形
};

void StoreSharedNeighborhood(int2 idx, float4 radiance, float variance, float3 normal, float depth)
{
    gShared0[idx.y][idx.x] = PackHalf2(radiance.xy);
    gShared1[idx.y][idx.x] = PackHalf2(radiance.zw);
    gShared2[idx.y][idx.x] = PackHalf2(normal.xy);
    gShared3[idx.y][idx.x] = PackHalf2(float2(normal.z, variance));
    gSharedDepth[idx.y][idx.x] = depth;
}

NeighborhoodSample LoadSharedNeighborhood(int2 idx)
{
    NeighborhoodSample s;
    s.radiance = float4(UnpackHalf2(gShared0[idx.y][idx.x]), UnpackHalf2(gShared1[idx.y][idx.x]));
    const float2 nxy = UnpackHalf2(gShared2[idx.y][idx.x]);
    const float2 nzv = UnpackHalf2(gShared3[idx.y][idx.x]);
    s.normal = float3(nxy, nzv.x);
    s.variance = nzv.y;
    s.depth = gSharedDepth[idx.y][idx.x];
    return s;
}

void LoadNeighborhood(int2 pixel, out float4 radiance, out float variance, out float3 normal, out float depth)
{
    const int2 clamped = clamp(pixel, int2(0, 0), int2(ScreenSize()) - 1);
    radiance = LoadRadiance(clamped);
    Texture2D<float2> momentsTex = (DescriptorHandle<Texture2D<float2>>)gSsrDenoise.momentsSrv;
    variance = TileActive(clamped) ? momentsTex.Load(int3(clamped, 0)).x : 0.0; // 対象外のタイルは 1 が書いていない
    normal = LoadNormal(clamped);
    depth = LinearViewZ(LoadDepth(clamped));
}

void InitializeSharedNeighborhood(int2 dispatchThreadId, int2 groupThreadId)
{
    const int2 offsets[4] = { int2(0, 0), int2(8, 0), int2(0, 8), int2(8, 8) };
    const int2 origin = dispatchThreadId - 4;
    float4 radiance[4];
    float variance[4];
    float3 normal[4];
    float depth[4];
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        LoadNeighborhood(origin + offsets[i], radiance[i], variance[i], normal[i], depth[i]);
    }
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        StoreSharedNeighborhood(groupThreadId + offsets[j], radiance[j], variance[j], normal[j], depth[j]);
    }
}

float EdgeStoppingNormalWeight(float3 normalP, float3 normalQ)
{
    return pow(max(dot(normalP, normalQ), 0.0), kPrefilterNormalSigma);
}

float EdgeStoppingDepthWeight(float centerDepth, float neighborDepth)
{
    return exp(-abs(centerDepth - neighborDepth) * centerDepth * kPrefilterDepthSigma);
}

float RadianceWeight(float3 centerRadiance, float3 neighborRadiance, float variance)
{
    return max(exp(-(kRadianceWeightBias + variance * kRadianceWeightVarianceK) * length(centerRadiance - neighborRadiance)), 1.0e-2);
}

/**
* 15 タップ(Halton(2,3) を [−3, 3] に伸ばした点)の重みつき平均。重み = 法線 × 深度 × 放射輝度 × 分散。
* Zen の変更: 色は重み × 信頼度で(ミスは標本なし)、信頼度は法線 × 深度 × 分散の重みで平均する(= 近傍の被覆率)。
*/
void ResolveSpatial(int2 sharedCenter, float3 avgRadiance, NeighborhoodSample center, out float4 resolvedRadiance, out float resolvedVariance)
{
    const float centerWeight = RadianceWeight(avgRadiance, center.radiance.rgb, center.variance);
    const float centerColorWeight = centerWeight * saturate(center.radiance.a);
    float accumulatedWeight = centerWeight;
    float accumulatedColorWeight = centerColorWeight;
    float3 accumulatedRadiance = center.radiance.rgb * centerColorWeight;
    float accumulatedConfidence = center.radiance.a * centerWeight;
    float accumulatedVariance = center.variance * centerColorWeight * centerColorWeight;
    const int2 offsets[15] = {
        int2(0, 1), int2(-2, 1), int2(2, -3), int2(-3, 0), int2(1, 2), int2(-1, -2), int2(3, 0), int2(-3, 3),
        int2(0, -3), int2(-1, -1), int2(2, 1), int2(-2, -2), int2(1, 0), int2(0, 2), int2(3, -1) };
    const float varianceWeight = max(kPrefilterVarianceBias, 1.0 - exp(-(center.variance * kPrefilterVarianceWeight)));
    for (int i = 0; i < 15; ++i)
    {
        const NeighborhoodSample neighbor = LoadSharedNeighborhood(sharedCenter + offsets[i]);
        float weight = EdgeStoppingNormalWeight(center.normal, neighbor.normal);
        weight *= EdgeStoppingDepthWeight(center.depth, neighbor.depth);
        weight *= varianceWeight;
        accumulatedWeight += weight;
        accumulatedConfidence += weight * neighbor.radiance.a;
        const float colorWeight = weight * RadianceWeight(avgRadiance, neighbor.radiance.rgb, center.variance) * saturate(neighbor.radiance.a);
        accumulatedColorWeight += colorWeight;
        accumulatedRadiance += colorWeight * neighbor.radiance.rgb;
        accumulatedVariance += colorWeight * colorWeight * neighbor.variance;
    }
    resolvedRadiance.a = accumulatedConfidence / max(accumulatedWeight, 1.0e-6);
    if (accumulatedColorWeight > 1.0e-6)
    {
        resolvedRadiance.rgb = accumulatedRadiance / accumulatedColorWeight;
        resolvedVariance = accumulatedVariance / (accumulatedColorWeight * accumulatedColorWeight);
    }
    else
    {
        resolvedRadiance.rgb = center.radiance.rgb;
        resolvedVariance = center.variance;
    }
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrDenoisePrefilter(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const int2 localId = int2(groupThreadId.xy);
    const int2 pixel = TileOrigin(groupId.x) + localId; // タイル一覧の DispatchIndirect
    InitializeSharedNeighborhood(pixel, localId);
    GroupMemoryBarrierWithGroupSync();
    if (any(pixel >= int2(ScreenSize())))
    {
        return;
    }
    const int2 sharedCenter = localId + 4;
    const NeighborhoodSample center = LoadSharedNeighborhood(sharedCenter);
    const float roughness = LoadRoughness(pixel);
    float4 resolvedRadiance = center.radiance;
    float resolvedVariance = center.variance;
    const bool needsDenoiser = center.variance > 0.0 && roughness < gSsrDenoise.roughnessThreshold && roughness >= 0.0001;
    if (needsDenoiser)
    {
        ResolveSpatial(sharedCenter, SampleAverageRadiance(AverageUv(pixel)), center, resolvedRadiance, resolvedVariance);
    }
    RWTexture2D<float4> radianceOut = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.prefilteredUav;
    RWTexture2D<float2> momentsOut = (DescriptorHandle<RWTexture2D<float2>>)gSsrDenoise.prefilteredMomentsUav;
    Texture2D<float2> momentsIn = (DescriptorHandle<Texture2D<float2>>)gSsrDenoise.momentsSrv;
    radianceOut[pixel] = resolvedRadiance;
    momentsOut[pixel] = float2(resolvedVariance, momentsIn.Load(int3(pixel, 0)).y);
}

//----------------------------------------------------------------------
// 3. テンポラル(履歴の箱クリップ + 標本数で決めた蓄積)。次フレームの履歴も書く。
//----------------------------------------------------------------------

float4 LoadPrefiltered(int2 pixel)
{
    if (any(pixel < int2(0, 0)) || any(pixel >= int2(ScreenSize())) || !TileActive(pixel))
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    Texture2D<float4> tex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.prefilteredSrv;
    return tex.Load(int3(pixel, 0));
}

void InitializeSharedPrefiltered(int2 dispatchThreadId, int2 groupThreadId)
{
    const int2 offsets[4] = { int2(0, 0), int2(8, 0), int2(0, 8), int2(8, 8) };
    const int2 origin = dispatchThreadId - 4;
    float4 values[4];
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        values[i] = LoadPrefiltered(origin + offsets[i]);
    }
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        StoreSharedRadiance(groupThreadId + offsets[j], values[j]);
    }
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsrDenoiseResolveTemporal(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    const int2 localId = int2(groupThreadId.xy);
    // グループ = タイル(8×8)。対象外のタイルはグループ一様に term 0・標本数 0 と履歴だけ書いて抜ける(同期の前・全スレッド同じ分岐)。
    if (!TileActive(pixel))
    {
        if (all(pixel < int2(ScreenSize())))
        {
            RWTexture2D<float4> outputInactive = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.outputUav;
            RWTexture2D<float2> momentsInactive = (DescriptorHandle<RWTexture2D<float2>>)gSsrDenoise.outMomentsUav;
            RWTexture2D<float4> surfaceInactive = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.outSurfaceUav;
            RWTexture2D<float> depthInactive = (DescriptorHandle<RWTexture2D<float>>)gSsrDenoise.outDepthUav;
            const float depthInactiveValue = LoadDepth(pixel);
            outputInactive[pixel] = float4(0.0, 0.0, 0.0, 0.0);
            momentsInactive[pixel] = float2(0.0, 0.0);
            surfaceInactive[pixel] = float4(depthInactiveValue > 0.0 ? LoadNormal(pixel) : float3(0.0, 1.0, 0.0), LoadRoughness(pixel));
            depthInactive[pixel] = depthInactiveValue;
        }
        return;
    }
    InitializeSharedPrefiltered(pixel, localId);
    GroupMemoryBarrierWithGroupSync();
    if (any(pixel >= int2(ScreenSize())))
    {
        return;
    }
    const int2 sharedCenter = localId + 4;

    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.outputUav;
    RWTexture2D<float2> momentsOut = (DescriptorHandle<RWTexture2D<float2>>)gSsrDenoise.outMomentsUav;
    RWTexture2D<float4> surfaceOut = (DescriptorHandle<RWTexture2D<float4>>)gSsrDenoise.outSurfaceUav;
    RWTexture2D<float> depthOut = (DescriptorHandle<RWTexture2D<float>>)gSsrDenoise.outDepthUav;
    Texture2D<float2> prefilteredMoments = (DescriptorHandle<Texture2D<float2>>)gSsrDenoise.prefilteredMomentsSrv;
    Texture2D<float4> reprojectedTex = (DescriptorHandle<Texture2D<float4>>)gSsrDenoise.reprojectedSrv;

    // 次フレームの履歴(法線・粗さ・深度)は今フレームの G-Buffer から(全画素)。
    const float depth = LoadDepth(pixel);
    const float roughness = LoadRoughness(pixel);
    surfaceOut[pixel] = float4(depth > 0.0 ? LoadNormal(pixel) : float3(0.0, 1.0, 0.0), roughness);
    depthOut[pixel] = depth;

    // SSR の無い画素は term 0・標本数 0。このパスは全画素で回る(次フレームの履歴を全域に書く)。
    if (depth <= 0.0 || roughness >= gSsrDenoise.roughnessThreshold)
    {
        output[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        momentsOut[pixel] = float2(0.0, 0.0);
        return;
    }
    float4 newSignal = LoadSharedRadiance(sharedCenter);
    const float2 moments = prefilteredMoments.Load(int3(pixel, 0));
    float newVariance = moments.x;
    {
        const float numSamples = moments.y;
        const float3 avgRadiance = SampleAverageRadiance(AverageUv(pixel));
        const float4 oldSignal = reprojectedTex.Load(int3(pixel, 0));
        Moments local = EstimateLocalNeighborhood(sharedCenter);
        // 局所の統計で履歴を箱にクリップ(幅 = 標準偏差 + 平均との差、× 安定係数 × 1.4)。
        const float3 colorStd = (sqrt(local.variance) + length(local.mean - avgRadiance)) * gSsrDenoise.temporalStability * 1.4;
        local.mean = lerp(local.mean, avgRadiance, 0.2);
        const float3 clippedOld = ClipAabb(local.mean - colorStd, local.mean + colorStd, oldSignal.rgb);
        const float accumulationSpeed = 1.0 / max(numSamples, 1.0);
        const float weight = 1.0 - accumulationSpeed;
        // 標本が少ないうちは平均へ寄せ、外れ値は平均の箱で切る(色のある画素だけ。ミスの色 0 は標本なし)。
        if (newSignal.a > 0.0)
        {
            newSignal.rgb = lerp(newSignal.rgb, avgRadiance, 1.0 / max(numSamples + 1.0, 1.0));
            newSignal.rgb = ClipAabb(avgRadiance - colorStd, avgRadiance + colorStd, newSignal.rgb);
        }
        // 履歴と混ぜる。Zen の変更: 信頼度(被覆率)は同じ重みで蓄積し、色は信頼度で前乗算して混ぜる
        // (今フレームがミスでも履歴の色は残り、信頼度だけが下がっていく = 従来のテンポラルと同じ性質)。
        const float4 clippedHistory = float4(clippedOld, max(oldSignal.a, 0.0) * (gSsrDenoise.historyValid != 0 ? 1.0 : 0.0));
        newSignal = MixByConfidence(newSignal, clippedHistory, weight);
        newVariance = lerp(ComputeTemporalVariance(newSignal.rgb, clippedOld), newVariance, weight);
        if (any(isinf(newSignal)) || any(isnan(newSignal)) || isinf(newVariance) || isnan(newVariance))
        {
            newSignal = float4(0.0, 0.0, 0.0, 0.0);
            newVariance = 0.0;
        }
    }
    // 粗さの上限はハードカットせずフェード(Ssr.slang の CsSsrResolve と同じ式。閾値をまたぐ材質のポップ防止。
    // 信頼度は合成の lerp 係数なので下層のプローブ反射へ滑らかに引き継がれる)。
    newSignal.a *= 1.0 - smoothstep(gSsrDenoise.roughnessThreshold * 0.8, gSsrDenoise.roughnessThreshold, roughness);
    output[pixel] = newSignal;
    momentsOut[pixel] = float2(newVariance, moments.y);
}
// @thirdparty End - FidelityFX-SDK
