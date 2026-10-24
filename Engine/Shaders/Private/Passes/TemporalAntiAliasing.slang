// 既定の TAA(Docs/Design/TemporalAntiAliasing.md)。内部解像度・等倍。HDR シーンカラー(雲合成後・トーンマップ前)へ蓄積する。
//  CsTaaClear    : 再構成深度(R32_UINT)を 0(reverse-Z の最遠)で埋める
//  CsTaaPrepare  : 3×3 で最も手前の深度の座標の動き(velocity か カメラ再投影)= dilated MV。その深度を前フレームの位置へ散らす
//                  (InterlockedMax = reverse-Z で最も手前)。最も手前 / 最も奥の深度も残す
//  CsTaaResolve  : ディスオクルージョン・蓄積カウンタ・現フレームの再構成(ジッタの位置を考えた Lanczos-2)・履歴(Catmull-Rom + dering)・
//                  楕円体のクリップ・可逆トーンマップの空間での混合 → 履歴の色(RGBA16F・a = シーンの a)と蓄積(R8)
//  CsTaaSharpen  : RCAS(任意。履歴は汚さず別のテクスチャへ)
// 動きの規約: dilated MV = 前フレームの UV − 今の UV(prevUv = uv + mv)。エンジンの velocity は prevUv = uv − velocity。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(静的サンプラの正典)
import ZnShaders.Core.View;         // PreviousUvFromCameraMotion
import ZnShaders.Core.Sampling;     // SampleCatmullRom5
import ZnShaders.PostProcess.TemporalAntiAliasing;

static const uint kTaaInvalidIndex = 0xFFFFFFFF;

struct TaaConstants
{
    uint colorIndex;              // 今フレームの HDR(RGBA16F)SRV
    uint depthIndex;              // シーン深度(reverse-Z)SRV
    uint velocityIndex;           // エンジンの velocity(RG16F・UV・動く物だけ)SRV
    uint reactiveIndex;           // リアクティブマスク(R8)SRV。kTaaInvalidIndex = 無し

    uint historyColorIndex;       // 前フレームの履歴の色(RGBA16F・露出を掛けない線形)SRV
    uint historyAccumulationIndex;// 前フレームの蓄積カウンタ(R8)SRV
    uint dilatedMotionIndex;      // dilated MV(RG16F)SRV
    uint dilatedMotionUav;        //   同 UAV

    uint dilatedDepthIndex;       // RG32F: x = 3×3 で最も手前の深度(デバイス値)、y = 最も奥の線形の深度(m)SRV
    uint dilatedDepthUav;         //   同 UAV
    uint reconstructedDepthIndex; // 前フレームの位置へ散らした最も手前の深度(R32_UINT = asuint)SRV
    uint reconstructedDepthUav;   //   同 UAV

    uint outputColorUav;          // 今フレームの履歴の色(= 出力)UAV
    uint outputAccumulationUav;   // 今フレームの蓄積カウンタ UAV
    uint sharpenInputIndex;       // シャープンの入力(= 出力の色)SRV
    uint sharpenOutputUav;        // シャープンの出力 UAV

    uint width;
    uint height;
    uint historyValid;            // 0 = 履歴なし(初回 / リサイズ / カメラカット)
    uint _pad0;

    float4 depthToLinear;         // 投影の z・w 行 (A, B, C, D): 線形の深度 = -(B - d·D) / (d·C - A)(透視・正射影の両方)
    float sharpness;              // RCAS の強さ(exp2(-stops))
    float _pad1;
    float _pad2;
    float _pad3;
};
ConstantBuffer<TaaConstants> gTemporalAA : register(b2);

float TaaLinearDepthMeters(float deviceDepth)
{
    const float4 k = gTemporalAA.depthToLinear;
    const float denominator = deviceDepth * k.z - k.x;
    if (abs(denominator) < 1.0e-12)
    {
        return kTaaFp16Max; // 無限遠(reverse-Z の d = 0)
    }
    return min(abs((k.y - deviceDepth * k.w) / denominator), kTaaFp16Max);
}

bool TaaOnScreen(int2 p, int2 size)
{
    return all(p >= int2(0, 0)) && all(p < size);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTaaClear(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gTemporalAA.width || dtid.y >= gTemporalAA.height)
    {
        return;
    }
    RWTexture2D<uint> reconstructed = (DescriptorHandle<RWTexture2D<uint>>)gTemporalAA.reconstructedDepthUav;
    reconstructed[dtid.xy] = 0u;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTaaPrepare(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gTemporalAA.width || dtid.y >= gTemporalAA.height)
    {
        return;
    }
    const int2 pixel = int2(dtid.xy);
    const int2 size = int2(gTemporalAA.width, gTemporalAA.height);
    const float2 sizeF = float2(size);

    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gTemporalAA.depthIndex;
    Texture2D<float2> velocityTex = (DescriptorHandle<Texture2D<float2>>)gTemporalAA.velocityIndex;

    // ---- 3×3 で最も手前(reverse-Z = 最大)と最も奥の深度。 ----
    float nearest = depthTex.Load(int3(pixel, 0)).x;
    float farthest = nearest;
    int2 nearestPixel = pixel;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 p = pixel + int2(dx, dy);
            if ((dx == 0 && dy == 0) || !TaaOnScreen(p, size))
            {
                continue;
            }
            const float d = depthTex.Load(int3(p, 0)).x;
            if (d > nearest)
            {
                nearest = d;
                nearestPixel = p;
            }
            farthest = min(farthest, d);
        }
    }

    // ---- その座標の動き。velocity があれば使い、無ければ(静止物・空)カメラの動きで再投影する。 ----
    const float2 nearestUv = (float2(nearestPixel) + 0.5) / sizeF;
    const float2 velocity = velocityTex.Load(int3(nearestPixel, 0));
    const float2 prevUv = any(velocity != 0.0)
        ? nearestUv - velocity
        : PreviousUvFromCameraMotion(gViewParams.invViewProjUnjittered, gViewParams.prevViewProj, nearestUv, nearest);
    const float2 motion = prevUv - nearestUv;

    RWTexture2D<float2> dilatedMotion = (DescriptorHandle<RWTexture2D<float2>>)gTemporalAA.dilatedMotionUav;
    RWTexture2D<float2> dilatedDepth = (DescriptorHandle<RWTexture2D<float2>>)gTemporalAA.dilatedDepthUav;
    dilatedMotion[pixel] = motion;
    dilatedDepth[pixel] = float2(nearest, TaaLinearDepthMeters(farthest));

    // ---- 最も手前の深度を前フレームの位置(bilinear の 4 テクセル)へ散らす。小さな動きは 0 に丸める(静止画素は自分の位置へ)。 ----
    const float nearestMeters = TaaLinearDepthMeters(nearest);
    const float2 scatterMotion = TaaVelocity4K(motion) > TaaReconstructedDepthVelocityThreshold(nearestMeters) ? motion : float2(0.0, 0.0);
    const float2 uv = (float2(pixel) + 0.5) / sizeF;
    const float2 reprojectedPx = (uv + scatterMotion) * sizeF - 0.5;
    const int2 basePx = int2(floor(reprojectedPx));
    const float2 f = reprojectedPx - float2(basePx);
    const float weights[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
    const int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
    RWTexture2D<uint> reconstructed = (DescriptorHandle<RWTexture2D<uint>>)gTemporalAA.reconstructedDepthUav;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const int2 p = basePx + offsets[i];
        if (weights[i] > kTaaReconstructedDepthWeightThreshold && TaaOnScreen(p, size))
        {
            uint previousValue;
            InterlockedMax(reconstructed[p], asuint(nearest), previousValue);
        }
    }
}

float TaaComputeDisocclusion(float2 uv, float2 motion, float nearestDevice, float2 sizeF)
{
    const float zCurrent = TaaLinearDepthMeters(nearestDevice);
    const float2 scatterMotion = TaaVelocity4K(motion) > TaaReconstructedDepthVelocityThreshold(zCurrent) ? motion : float2(0.0, 0.0);
    const float2 reprojectedPx = (uv + scatterMotion) * sizeF - 0.5;
    const int2 basePx = int2(floor(reprojectedPx));
    const float2 f = reprojectedPx - float2(basePx);
    const float weights[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
    const int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
    Texture2D<uint> reconstructed = (DescriptorHandle<Texture2D<uint>>)gTemporalAA.reconstructedDepthIndex;
    const int2 size = int2(sizeF);
    bool potential = true;
    float disocclusion = 0.0;
    float weightSum = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const int2 p = clamp(basePx + offsets[i], int2(0, 0), size - 1);
        if (potential && weights[i] > kTaaReconstructedDepthWeightThreshold)
        {
            const float previousNearest = asfloat(reconstructed.Load(int3(p, 0)));
            TaaAccumulateDisocclusionTap(zCurrent, TaaLinearDepthMeters(previousNearest), weights[i], sizeF,
                potential, disocclusion, weightSum);
        }
    }
    return TaaFinishDisocclusion(potential, disocclusion, weightSum);
}

// 現フレームの 3×3 のタップの重み(Lanczos-2 / 整流の箱のガウス)。ジッタだけで決まり全画素で同じなので、グループで 1 回だけ求める。
groupshared float gsTaaTapLanczos[9];
groupshared float gsTaaTapGaussian[9];

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTaaResolve(uint3 dtid : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    // ジッタ: NDC で +jitter → 画面(y 下向き)で (jx, -jy)·size/2 ピクセルずれる。タップの見ている位置 = タップの中心 − ずれ。
    if (groupIndex < 9)
    {
        const float2 jitterShift = float2(gViewParams.jitter.x, -gViewParams.jitter.y) * float2(gTemporalAA.width, gTemporalAA.height) * 0.5;
        const float2 offset = float2(int(groupIndex % 3) - 1, int(groupIndex / 3) - 1) - jitterShift;
        const float offsetSq = dot(offset, offset);
        gsTaaTapLanczos[groupIndex] = TaaLanczos2ApproxSq(offsetSq);
        gsTaaTapGaussian[groupIndex] = exp(-2.3 * offsetSq);
    }
    GroupMemoryBarrierWithGroupSync();
    if (dtid.x >= gTemporalAA.width || dtid.y >= gTemporalAA.height)
    {
        return;
    }
    const int2 pixel = int2(dtid.xy);
    const int2 size = int2(gTemporalAA.width, gTemporalAA.height);
    const float2 sizeF = float2(size);
    const float2 texelSize = 1.0 / sizeF;
    const float2 uv = (float2(pixel) + 0.5) * texelSize;
    const float exposure = max(ResolveViewExposure(gViewParams), 1.0e-12);

    Texture2D<float4> colorTex = (DescriptorHandle<Texture2D<float4>>)gTemporalAA.colorIndex;
    Texture2D<float2> dilatedMotionTex = (DescriptorHandle<Texture2D<float2>>)gTemporalAA.dilatedMotionIndex;
    Texture2D<float2> dilatedDepthTex = (DescriptorHandle<Texture2D<float2>>)gTemporalAA.dilatedDepthIndex;
    RWTexture2D<float4> outputColor = (DescriptorHandle<RWTexture2D<float4>>)gTemporalAA.outputColorUav;
    RWTexture2D<float> outputAccumulation = (DescriptorHandle<RWTexture2D<float>>)gTemporalAA.outputAccumulationUav;

    const float2 motion = dilatedMotionTex.Load(int3(pixel, 0));
    const float2 depths = dilatedDepthTex.Load(int3(pixel, 0)); // x = 最も手前(デバイス値)、y = 最も奥(m)
    const float2 prevUv = uv + motion;
    const bool inside = gTemporalAA.historyValid != 0 && all(prevUv >= 0.0) && all(prevUv <= 1.0);
    const float velocity4K = TaaVelocity4K(motion);

    float reactive = 0.0;
    if (gTemporalAA.reactiveIndex != kTaaInvalidIndex)
    {
        Texture2D<float> reactiveTex = (DescriptorHandle<Texture2D<float>>)gTemporalAA.reactiveIndex;
        reactive = saturate(reactiveTex.Load(int3(pixel, 0)));
    }

    // ---- ディスオクルージョンと蓄積カウンタ。 ----
    const float disocclusion = inside ? TaaComputeDisocclusion(uv, motion, depths.x, sizeF) : 0.0;
    float previousAccumulation = 0.0;
    if (inside)
    {
        Texture2D<float> historyAccumulation = (DescriptorHandle<Texture2D<float>>)gTemporalAA.historyAccumulationIndex;
        previousAccumulation = saturate(historyAccumulation.SampleLevel(gLinearClamp, prevUv, 0));
    }
    float storedAccumulation;
    const float accumulation = TaaUpdateAccumulation(previousAccumulation, reactive, disocclusion, storedAccumulation);

    // ---- 現フレームの再構成: 3×3 をジッタの位置を考えた Lanczos-2 で。整流の箱(ガウスの重みの平均・σ)と dering の最小・最大も同時に。 ----
    float3 lanczosSum = 0.0;
    float lanczosWeight = 0.0;
    float3 boxSum = 0.0;
    float3 boxSqSum = 0.0;
    float boxWeight = 0.0;
    float3 initialSum = 0.0; // 新しい画素用: 可逆トーンマップ後のガウス平均
    float3 aabbMin = float3(3.0e38, 3.0e38, 3.0e38);
    float3 aabbMax = float3(-3.0e38, -3.0e38, -3.0e38);
    float centerAlpha = 1.0;
    float3 centerRgb = 0.0;
    [unroll]
    for (int ty = -1; ty <= 1; ++ty)
    {
        [unroll]
        for (int tx = -1; tx <= 1; ++tx)
        {
            const int2 p = pixel + int2(tx, ty);
            if (!TaaOnScreen(p, size))
            {
                continue;
            }
            const float4 sampleColor = colorTex.Load(int3(p, 0));
            if (tx == 0 && ty == 0)
            {
                centerAlpha = sampleColor.a;
                centerRgb = sampleColor.rgb;
            }
            const float3 exposed = max(sampleColor.rgb, 0.0) * exposure;
            const float3 ycocg = TaaRgbToYCoCg(exposed);
            const uint tap = uint((ty + 1) * 3 + (tx + 1));
            const float lanczos = gsTaaTapLanczos[tap];
            lanczosSum += ycocg * lanczos;
            lanczosWeight += lanczos;
            const float gaussian = gsTaaTapGaussian[tap];
            boxSum += ycocg * gaussian;
            boxSqSum += ycocg * ycocg * gaussian;
            boxWeight += gaussian;
            if (accumulation <= 0.0)
            {
                initialSum += TaaTonemap(exposed) * gaussian; // 新しい画素のときだけ使う
            }
            aabbMin = min(aabbMin, ycocg);
            aabbMax = max(aabbMax, ycocg);
        }
    }
    boxWeight = max(boxWeight, 1.0e-6);
    const float3 boxCenter = boxSum / boxWeight;
    const float3 boxStdDev = sqrt(abs(boxSqSum / boxWeight - boxCenter * boxCenter));

    // 新しい画素 = 蓄積が 0(画面外から来た・履歴なし・ディスオクルージョンや reactive で戻った)。履歴を使わない。
    const bool initialSample = accumulation <= 0.0;
    float3 resolvedExposed;
    if (initialSample)
    {
        // 新しい画素: ガウスの 3×3 平均(明るい点で汚れないよう可逆トーンマップの空間で平均)。
        resolvedExposed = TaaInverseTonemap(initialSum / boxWeight);
    }
    else
    {
        float3 current = boxCenter;
        float currentWeight = 0.0;
        if (lanczosWeight > 1.0e-3)
        {
            current = clamp(lanczosSum / lanczosWeight, aabbMin, aabbMax); // dering
            currentWeight = lanczosWeight * kTaaAverageLanczosWeightPerFrame;
        }

        // ---- 履歴: Catmull-Rom 5 タップ + 2×2(bilinear の足場)の最小・最大で dering。 ----
        Texture2D<float4> historyTex = (DescriptorHandle<Texture2D<float4>>)gTemporalAA.historyColorIndex;
        float3 history = SampleCatmullRom5(historyTex, gLinearClamp, prevUv, texelSize).rgb;
        {
            const float2 footprint = prevUv * sizeF - 0.5;
            const int2 base = int2(floor(footprint));
            const float3 h00 = historyTex.Load(int3(clamp(base, int2(0, 0), size - 1), 0)).rgb;
            const float3 h10 = historyTex.Load(int3(clamp(base + int2(1, 0), int2(0, 0), size - 1), 0)).rgb;
            const float3 h01 = historyTex.Load(int3(clamp(base + int2(0, 1), int2(0, 0), size - 1), 0)).rgb;
            const float3 h11 = historyTex.Load(int3(clamp(base + int2(1, 1), int2(0, 0), size - 1), 0)).rgb;
            history = clamp(history, min(min(h00, h10), min(h01, h11)), max(max(h00, h10), max(h01, h11)));
        }
        float3 historyYCoCg = TaaRgbToYCoCg(max(history, 0.0) * exposure);
        historyYCoCg = TaaClipHistoryToEllipsoid(historyYCoCg, boxCenter, boxStdDev, velocity4K, depths.y, accumulation, reactive);

        const float historyWeight = TaaBaseHistoryWeight(accumulation, velocity4K);
        resolvedExposed = TaaBlend(historyYCoCg, historyWeight, current, currentWeight);
    }

    float3 resolved = max(resolvedExposed, 0.0) / exposure;
    if (any(isnan(resolved)) || any(isinf(resolved)))
    {
        resolved = max(centerRgb, 0.0); // 数値の破綻は今フレームの値で置き換える(履歴へ伝播させない)
    }
    outputColor[pixel] = float4(resolved, centerAlpha);
    outputAccumulation[pixel] = storedAccumulation;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTaaSharpen(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gTemporalAA.width || dtid.y >= gTemporalAA.height)
    {
        return;
    }
    const int2 pixel = int2(dtid.xy);
    const int2 maxPixel = int2(gTemporalAA.width, gTemporalAA.height) - 1;
    const float exposure = max(ResolveViewExposure(gViewParams), 1.0e-12);
    Texture2D<float4> input = (DescriptorHandle<Texture2D<float4>>)gTemporalAA.sharpenInputIndex;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gTemporalAA.sharpenOutputUav;

    const float4 center = input.Load(int3(pixel, 0));
    const float3 b = TaaTonemap(max(input.Load(int3(clamp(pixel + int2(0, -1), int2(0, 0), maxPixel), 0)).rgb, 0.0) * exposure);
    const float3 d = TaaTonemap(max(input.Load(int3(clamp(pixel + int2(-1, 0), int2(0, 0), maxPixel), 0)).rgb, 0.0) * exposure);
    const float3 e = TaaTonemap(max(center.rgb, 0.0) * exposure);
    const float3 f = TaaTonemap(max(input.Load(int3(clamp(pixel + int2(1, 0), int2(0, 0), maxPixel), 0)).rgb, 0.0) * exposure);
    const float3 h = TaaTonemap(max(input.Load(int3(clamp(pixel + int2(0, 1), int2(0, 0), maxPixel), 0)).rgb, 0.0) * exposure);
    const float3 sharpened = TaaInverseTonemap(TaaRcas(b, d, e, f, h, gTemporalAA.sharpness)) / exposure;
    output[pixel] = float4(max(sharpened, 0.0), center.a);
}
