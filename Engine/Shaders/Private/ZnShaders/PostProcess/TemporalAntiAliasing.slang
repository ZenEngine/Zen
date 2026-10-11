// 既定の TAA の部品(Docs/Design/TemporalAntiAliasing.md)。Passes/TemporalAntiAliasing.slang が使う。
// 色空間・再構成の重み・ディスオクルージョン・整流・シャープンの式をここに集め、パスは読み書きの順番だけを持つ。
module "ZnShaders.PostProcess.TemporalAntiAliasing";

// 前フレームの深度の再構成で「動いていない」とみなす速さ(4K 換算のピクセル)は深度で変わる。0 m で 0.25、100 m 以遠で 0.75。
// 4K 換算 = UV 差分 × (3840, 2160)。解像度に依らず同じ閾値で動きを測るための尺度。
public static const float2 kTaaVelocityScale4K = float2(3840.0, 2160.0);

// @thirdparty Begin - FidelityFX-SDK
// 以下は AMD FidelityFX SDK v1.1.4 の FSR 3.1 アップスケーラ(sdk/include/FidelityFX/gpu/fsr3upscaler/ と fsr1/ffx_fsr1.h)の
// 式を Slang へ移したもの: 4K 換算の速さ・深度の再構成の閾値(common.h)/ ディスオクルージョン(prepare_reactivity.h
// ComputeDisocclusions)/ 蓄積カウンタ(prepare_reactivity.h UpdateAccumulation)/ Lanczos-2 の近似(sample.h)/
// YCoCg・最大チャンネルの可逆トーンマップ(common.h)/ 楕円体のクリップと履歴の重み(accumulate.h)/ RCAS(ffx_fsr1.h FsrRcasF)。
// 変更点: 共通の入出力(コールバック)を外して値を引数で受ける、半精度・Xbox の分岐を省く、ロック・輝度の不安定さ・
// シェーディングの変化の項を省く(既定の TAA では使わない)、RCAS は可逆トーンマップの空間で行う。
//
// This file is part of the FidelityFX SDK.
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

public static const float kTaaFp16Max = 65504.0;
// 再構成深度を書く / 読む bilinear の重みの下限(1e-3 × 10)。
public static const float kTaaReconstructedDepthWeightThreshold = 1.0e-2;
// 現フレームの再構成の重み(Lanczos の和)を、1 フレーム分の履歴の重みへ換算する係数(0.74 / 16)。
public static const float kTaaAverageLanczosWeightPerFrame = 0.74 / 16.0;
// 蓄積カウンタ: 1 フレームで足す量と、ディスオクルージョンで戻す下限。
public static const float kTaaAccumulationAddedPerFrame = 1.0 / 3.0;
public static const float kTaaMinDisocclusionAccumulation = -1.0 / 3.0;

public float TaaVelocity4K(float2 motionUv)
{
    return length(motionUv * kTaaVelocityScale4K);
}

/** 深度の再構成で「動いた」とみなす 4K 換算の速さの閾値(近いほど小さな動きも散らす)。 */
public float TaaReconstructedDepthVelocityThreshold(float depthMeters)
{
    return lerp(0.25, 0.75, saturate(depthMeters / 100.0));
}

public float3 TaaRgbToYCoCg(float3 rgb)
{
    return float3(0.25 * rgb.r + 0.5 * rgb.g + 0.25 * rgb.b,
                  0.5 * rgb.r - 0.5 * rgb.b,
                  -0.25 * rgb.r + 0.5 * rgb.g - 0.25 * rgb.b);
}

public float3 TaaYCoCgToRgb(float3 ycocg)
{
    return float3(ycocg.x + ycocg.y - ycocg.z, ycocg.x + ycocg.z, ycocg.x - ycocg.y - ycocg.z);
}

/** 最大チャンネルの Reinhard(可逆)。露出を掛けた線形色を [0, 1) へ寄せる。 */
public float3 TaaTonemap(float3 rgb)
{
    return rgb / (max(max(0.0, rgb.r), max(rgb.g, rgb.b)) + 1.0);
}

// 下限は元の fp16 の最小値(6.1e-5 = 露出後 約 1.6 万で頭打ち)より小さくする: fp32 で計算するので、露出後 約 1e6 まで
// 戻せる(太陽の円盤などの明るい画素を後段のブルームへ届ける)。それ以上は 1 − max の桁落ちで頭打ちになる。
public float3 TaaInverseTonemap(float3 rgb)
{
    return rgb / max(1.0e-7, 1.0 - max(rgb.r, max(rgb.g, rgb.b)));
}

/** Lanczos-2 の近似(FSR 1 の多項式)。入力は距離の 2 乗(4 = 半径 2 で打ち切り)。 */
public float TaaLanczos2ApproxSq(float x2)
{
    x2 = min(x2, 4.0);
    const float a = (2.0 / 5.0) * x2 - 1.0;
    const float b = (1.0 / 4.0) * x2 - 1.0;
    return ((25.0 / 16.0) * a * a - (25.0 / 16.0 - 1.0)) * (b * b);
}

/**
* 1 タップ分のディスオクルージョンの寄与。zCurrent = この画素の(3×3 で最も手前の)線形の深度、zPreviousNearest = 前フレームの
* 位置へ散らした現フレームの深度のうち最も手前のもの(同じ前フレームの位置に、より手前の物が来ていた = この画素は前フレームでは隠れていた)。
* separation が負(手前に何も来ていない)なら potential を倒す(4 タップのどれかで倒れたらディスオクルージョンではない)。
*/
public void TaaAccumulateDisocclusionTap(float zCurrent, float zPreviousNearest, float weight, float2 renderSize,
    inout bool potential, inout float disocclusion, inout float weightSum)
{
    const float depthDifference = zCurrent - zPreviousNearest;
    potential = potential && (depthDifference > 1.175494e-38);
    if (potential)
    {
        const float halfViewportWidth = length(renderSize * 0.5);
        const float depthThreshold = max(zCurrent, zPreviousNearest);
        const float kSeparation = 1.37e-05;
        const float requiredSeparation = kSeparation * halfViewportWidth * depthThreshold;
        disocclusion += saturate(requiredSeparation / depthDifference) * weight;
        weightSum += weight;
    }
}

public float TaaFinishDisocclusion(bool potential, float disocclusion, float weightSum)
{
    return (potential && weightSum > 0.0) ? saturate(1.0 - disocclusion / weightSum) : 0.0;
}

/**
* 蓄積カウンタ(0 → ⅓ → ⅔ → 1)。previous = 前フレームの値(画面外・履歴なしは 0)。reactive・ディスオクルージョンで戻す。
* 戻り値 = このフレームで使う値。stored = 次のフレームへ残す値。
*/
public float TaaUpdateAccumulation(float previous, float reactive, float disocclusion, out float stored)
{
    float accumulation = lerp(previous, 0.0, reactive);
    accumulation = lerp(accumulation, min(kTaaMinDisocclusionAccumulation, accumulation), disocclusion);
    accumulation *= (round(accumulation * 100.0) > 1.0) ? 1.0 : 0.0;
    stored = saturate(accumulation + kTaaAccumulationAddedPerFrame);
    return saturate(accumulation);
}

/** 履歴の基本の重み: 蓄積の値を、動き(4K 換算 0.5 px で飽和)に応じて 0.15 まで下げる。 */
public float TaaBaseHistoryWeight(float accumulation, float velocity4K)
{
    return min(accumulation, lerp(accumulation, 0.15, saturate(max(0.0, velocity4K) / 0.5)));
}

/**
* 楕円体のクリップ。履歴(YCoCg)が中心 ± 半径(輝度軸を 1.7 倍に広げた σ × 箱の倍率)の外なら表面へ射影する。
* 箱の倍率 = lerp(3, 1, T)。T は動き・近さ・蓄積の不足・reactive の最大(どれかが大きいほど狭く = 履歴を疑う)。
*/
public float3 TaaClipHistoryToEllipsoid(float3 history, float3 center, float3 stdDev, float velocity4K,
    float farthestDepthMeters, float accumulation, float reactive)
{
    const float velocityFactor = saturate(velocity4K / 20.0);
    const float distanceFactor = saturate(0.75 - farthestDepthMeters / 20.0);
    const float accumulationFactor = 1.0 - accumulation;
    const float reactiveFactor = sqrt(saturate(reactive));
    const float boxScaleT = max(velocityFactor, max(distanceFactor, max(accumulationFactor, reactiveFactor)));
    const float boxScale = lerp(3.0, 1.0, boxScaleT);
    const float3 scaledBoxVec = stdDev * float3(1.7, 1.0, 1.0) * boxScale;
    const float3 clampedScaledBoxVec = max(scaledBoxVec, float3(1.193e-7, 1.193e-7, 1.193e-7));
    const float3 transformed = (history - center) / clampedScaledBoxVec;
    if (length(transformed) > 1.0)
    {
        return normalize(transformed) * scaledBoxVec + center;
    }
    return history;
}

/**
* 履歴と現フレームの混合(YCoCg・露出を掛けた線形で受け、可逆トーンマップの空間で混ぜる)。
* historyWeight = 基本の重み、currentWeight = 現フレームの再構成の重み(Lanczos の和 × 0.74/16)。戻り値は RGB(露出を掛けた線形)。
*/
public float3 TaaBlend(float3 historyYCoCg, float historyWeight, float3 currentYCoCg, float currentWeight)
{
    historyWeight *= (historyWeight > 6.103515625e-05) ? 1.0 : 0.0;
    historyWeight = max(1.0e-3, historyWeight + currentWeight);
    const float3 historyTonemapped = TaaRgbToYCoCg(TaaTonemap(TaaYCoCgToRgb(historyYCoCg)));
    const float3 currentTonemapped = TaaRgbToYCoCg(TaaTonemap(TaaYCoCgToRgb(currentYCoCg)));
    const float alpha = saturate(currentWeight / historyWeight);
    return TaaInverseTonemap(TaaYCoCgToRgb(lerp(historyTonemapped, currentTonemapped, alpha)));
}

// RCAS の上限(これ以上は不自然になる)。
public static const float kTaaRcasLimit = 0.25 - (1.0 / 16.0);

/**
* RCAS(ノイズ抑制あり)。b / d / e / f / h = 上・左・中央・右・下(可逆トーンマップ後の [0, 1) の色)。sharpness = exp2(-stops)。
*/
public float3 TaaRcas(float3 b, float3 d, float3 e, float3 f, float3 h, float sharpness)
{
    const float bL = b.b * 0.5 + (b.r * 0.5 + b.g);
    const float dL = d.b * 0.5 + (d.r * 0.5 + d.g);
    const float eL = e.b * 0.5 + (e.r * 0.5 + e.g);
    const float fL = f.b * 0.5 + (f.r * 0.5 + f.g);
    const float hL = h.b * 0.5 + (h.r * 0.5 + h.g);
    float nz = 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
    const float lumaRange = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
    nz = saturate(abs(nz) / max(lumaRange, 1.0e-6));
    nz = -0.5 * nz + 1.0;
    const float3 mn4 = min(min(b, d), min(f, h));
    const float3 mx4 = max(max(b, d), max(f, h));
    const float3 hitMin = mn4 / max(4.0 * mx4, 1.0e-6);
    const float3 hitMax = (1.0 - mx4) / min(4.0 * mn4 - 4.0, -1.0e-6);
    const float3 lobeRgb = max(-hitMin, hitMax);
    float lobe = max(-kTaaRcasLimit, min(max(lobeRgb.r, max(lobeRgb.g, lobeRgb.b)), 0.0)) * sharpness;
    lobe *= nz;
    return (lobe * b + lobe * d + lobe * h + lobe * f + e) / (4.0 * lobe + 1.0);
}
// @thirdparty End - FidelityFX-SDK
