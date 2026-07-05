module "ZnShaders.PostProcess.XeGTAO";

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Copyright (C) 2016-2021, Intel Corporation
//
// SPDX-License-Identifier: MIT
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// XeGTAO is based on GTAO/GTSO "Jimenez et al. / Practical Real-Time Strategies for Accurate Indirect Occlusion",
// https://www.activision.com/cdn/research/Practical_Real_Time_Strategies_for_Accurate_Indirect_Occlusion_NEW%20VERSION_COLOR.pdf
//
// Implementation:  Filip Strugar (filip.strugar@intel.com), Steve Mccalla <stephen.mccalla@intel.com>         (\_/)
// Version:         1.30                                                                                      (='.'=)
// Details:         https://github.com/GameTechDev/XeGTAO                                                     (")_(")
///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// XeGTAO 1.30 の XeGTAO.h / XeGTAO.hlsli を Zen の Slang 規約へ移植したコアモジュール。
// エンジン依存部(リソースのロード・ノイズ・エントリポイント)は Ssao.slang 側にある。
//
// オリジナルからの変更点:
//  - min16float(lpfloat)は fp32 に固定(Slang/DXIL での挙動差を避ける。XE_GTAO_USE_HALF_FLOAT_PRECISION=0 相当)。
//    ただし作業深度テクスチャの格納は R16_Float なので、深度クランプ等は fp16 前提の値を使う。
//  - ベントノーマル(XE_GTAO_COMPUTE_BENT_NORMALS)とデバッグ可視化は未移植。AO term は可視率のみ。
//  - ヒューリスティック定数は動的供給(XE_GTAO_USE_DEFAULT_CONSTANTS=0 相当)。
//
// 座標系の前提(オリジナルと同じ):
//  - ビュー空間は x右・y上・z前方(+Z が奥)。Zen のビュー空間(右手系・-Z 前方)から使う場合、
//    呼び出し側で法線の z を反転すること(Ssao.slang の LoadViewspaceNormal 参照)。
//  - DepthUnpackConsts は viewZ = mul / (add - ndcDepth) で正の view 空間深度になるよう C++ 側で算出する。

// fp32 固定(オリジナルの lpfloat = min16float を置き換え)。
typealias lpfloat = float;
typealias lpfloat2 = float2;
typealias lpfloat3 = float3;
typealias lpfloat4 = float4;
typealias lpfloat3x3 = float3x3;

public static const int XE_GTAO_DEPTH_MIP_LEVELS = 5; // 5 固定(プリフィルタの実装がハードコード)
public static const int XE_GTAO_NUMTHREADS_X = 8;
public static const int XE_GTAO_NUMTHREADS_Y = 8;

static const float XE_GTAO_PI = 3.1415926535897932384626433832795;
static const float XE_GTAO_PI_HALF = 1.5707963267948966192313216916398;

// UNORM パッキング用スケール(デノイズ前の生の遮蔽項は 1 を超え得るが、平均化で 1 に収束する)。
public static const float XE_GTAO_OCCLUSION_TERM_SCALE = 1.5;

// C++ 側 GpuSsaoConstants の gtao 部と一致させること(96B)。メンバ名はオリジナル XeGTAO.h の GTAOConstants に合わせる。
public struct GtaoConstants
{
    public int2 ViewportSize;
    public float2 ViewportPixelSize; // 1.0 / ViewportSize

    public float2 DepthUnpackConsts;
    public float2 CameraTanHalfFOV;

    public float2 NDCToViewMul;
    public float2 NDCToViewAdd;

    public float2 NDCToViewMul_x_PixelSize;
    public float EffectRadius; // ワールド(view)空間の遮蔽半径
    public float EffectFalloffRange;

    public float RadiusMultiplier;
    public float Padding0;
    public float FinalValuePower;
    public float DenoiseBlurBeta;

    public float SampleDistributionPower;
    public float ThinOccluderCompensation;
    public float DepthMIPSamplingOffset;
    public int NoiseIndex; // TAA 使用時は frameIndex % 64、それ以外は 0
};

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

// 入力はスクリーン UV と view 空間深度、出力は view 空間位置。
public float3 XeGTAO_ComputeViewspacePosition(const float2 screenPos, const float viewspaceDepth, const GtaoConstants consts)
{
    float3 ret;
    ret.xy = (consts.NDCToViewMul * screenPos.xy + consts.NDCToViewAdd) * viewspaceDepth;
    ret.z = viewspaceDepth;
    return ret;
}

public float XeGTAO_ScreenSpaceToViewSpaceDepth(const float screenDepth, const GtaoConstants consts)
{
    const float depthLinearizeMul = consts.DepthUnpackConsts.x;
    const float depthLinearizeAdd = consts.DepthUnpackConsts.y;
    // Optimised version of "-cameraClipNear / (cameraClipFar - projDepth * (cameraClipFar - cameraClipNear)) * cameraClipFar"
    return depthLinearizeMul / (depthLinearizeAdd - screenDepth);
}

lpfloat4 XeGTAO_CalculateEdges(const lpfloat centerZ, const lpfloat leftZ, const lpfloat rightZ, const lpfloat topZ, const lpfloat bottomZ)
{
    lpfloat4 edgesLRTB = lpfloat4(leftZ, rightZ, topZ, bottomZ) - centerZ;

    const lpfloat slopeLR = (edgesLRTB.y - edgesLRTB.x) * 0.5;
    const lpfloat slopeTB = (edgesLRTB.w - edgesLRTB.z) * 0.5;
    const lpfloat4 edgesLRTBSlopeAdjusted = edgesLRTB + lpfloat4(slopeLR, -slopeLR, slopeTB, -slopeTB);
    edgesLRTB = min(abs(edgesLRTB), abs(edgesLRTBSlopeAdjusted));
    return saturate(1.25 - edgesLRTB / (centerZ * 0.011));
}

// エッジのパック: 1 エッジ 2bit で 4 段階(0, 0.33, 0.66, 1)の勾配を持たせる。
lpfloat XeGTAO_PackEdges(lpfloat4 edgesLRTB)
{
    edgesLRTB = round(saturate(edgesLRTB) * 2.9);
    return dot(edgesLRTB, lpfloat4(64.0 / 255.0, 16.0 / 255.0, 4.0 / 255.0, 1.0 / 255.0));
}

public lpfloat4 XeGTAO_UnpackEdges(lpfloat packedVal)
{
    const uint packed = (uint)(packedVal * 255.5);
    lpfloat4 edgesLRTB;
    edgesLRTB.x = lpfloat((packed >> 6) & 0x03) / 3.0;
    edgesLRTB.y = lpfloat((packed >> 4) & 0x03) / 3.0;
    edgesLRTB.z = lpfloat((packed >> 2) & 0x03) / 3.0;
    edgesLRTB.w = lpfloat((packed >> 0) & 0x03) / 3.0;
    return saturate(edgesLRTB);
}

// http://h14s.p5r.org/2012/09/0x5f3759df.html, [Drobot2014a] Low Level Optimizations for GCN
lpfloat XeGTAO_FastSqrt(float x)
{
    return (lpfloat)asfloat(0x1fbd1df5 + (asint(x) >> 1));
}

// 入力 [-1, 1]・出力 [0, PI]。https://seblagarde.wordpress.com/2014/12/01/inverse-trigonometric-functions-gpu-optimization-for-amd-gcn-architecture/
lpfloat XeGTAO_FastACos(lpfloat inX)
{
    const lpfloat PI = 3.141593;
    const lpfloat HALF_PI = 1.570796;
    const lpfloat x = abs(inX);
    lpfloat res = -0.156583 * x + HALF_PI;
    res *= XeGTAO_FastSqrt(1.0 - x);
    return (inX >= 0) ? res : PI - res;
}

void XeGTAO_OutputWorkingTerm(const uint2 pixCoord, lpfloat visibility, RWTexture2D<uint> outWorkingAOTerm)
{
    visibility = saturate(visibility / XE_GTAO_OCCLUSION_TERM_SCALE);
    outWorkingAOTerm[pixCoord] = uint(visibility * 255.0 + 0.5);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// メインパス。sliceCount / stepsPerSlice は品質レベル(エントリポイント)ごとの定数。
// viewspaceNormal は XeGTAO 規約のビュー空間(+Z 前方)であること。
public void XeGTAO_MainPass(const uint2 pixCoord, lpfloat sliceCount, lpfloat stepsPerSlice, const lpfloat2 localNoise,
    lpfloat3 viewspaceNormal, const GtaoConstants consts,
    Texture2D<lpfloat> sourceViewspaceDepth, SamplerState depthSampler,
    RWTexture2D<uint> outWorkingAOTerm, RWTexture2D<float> outWorkingEdges)
{
    const float2 normalizedScreenPos = (float2(pixCoord) + float2(0.5, 0.5)) * consts.ViewportPixelSize;

    const lpfloat4 valuesUL = sourceViewspaceDepth.GatherRed(depthSampler, float2(pixCoord) * consts.ViewportPixelSize);
    const lpfloat4 valuesBR = sourceViewspaceDepth.GatherRed(depthSampler, float2(pixCoord) * consts.ViewportPixelSize, int2(1, 1));

    // 中心の view 空間 Z
    lpfloat viewspaceZ = valuesUL.y;

    // 左・上・右・下の view 空間 Z
    const lpfloat pixLZ = valuesUL.x;
    const lpfloat pixTZ = valuesUL.z;
    const lpfloat pixRZ = valuesBR.z;
    const lpfloat pixBZ = valuesBR.x;

    const lpfloat4 edgesLRTB = XeGTAO_CalculateEdges(viewspaceZ, pixLZ, pixRZ, pixTZ, pixBZ);
    outWorkingEdges[pixCoord] = XeGTAO_PackEdges(edgesLRTB);

    // 深度バッファ精度起因のアーティファクト回避のため、中心をわずかにカメラ側へ寄せる(R16F 深度向けの値)。
    viewspaceZ *= 0.99920;

    const float3 pixCenterPos = XeGTAO_ComputeViewspacePosition(normalizedScreenPos, viewspaceZ, consts);
    const lpfloat3 viewVec = (lpfloat3)normalize(-pixCenterPos);

    const lpfloat effectRadius = (lpfloat)consts.EffectRadius * (lpfloat)consts.RadiusMultiplier;
    const lpfloat sampleDistributionPower = (lpfloat)consts.SampleDistributionPower;
    const lpfloat thinOccluderCompensation = (lpfloat)consts.ThinOccluderCompensation;
    const lpfloat falloffRange = (lpfloat)consts.EffectFalloffRange * effectRadius;

    const lpfloat falloffFrom = effectRadius * (1.0 - (lpfloat)consts.EffectFalloffRange);

    // フェードアウトの事前計算
    const lpfloat falloffMul = -1.0 / falloffRange;
    const lpfloat falloffAdd = falloffFrom / falloffRange + 1.0;

    lpfloat visibility = 0;

    // "Algorithm 1"(論文)参照
    {
        const lpfloat noiseSlice = localNoise.x;
        const lpfloat noiseSample = localNoise.y;

        // オフセットがほぼピクセルサイズ未満なら最小距離まで押し出す
        const lpfloat pixelTooCloseThreshold = 1.3;

        // pixCoord における view 空間ピクセルサイズの近似
        const float2 pixelDirRBViewspaceSizeAtCenterZ = float2(viewspaceZ, viewspaceZ) * consts.NDCToViewMul_x_PixelSize;

        const lpfloat screenspaceRadius = effectRadius / (lpfloat)pixelDirRBViewspaceSizeAtCenterZ.x;

        // 小さなスクリーン半径のフェードアウト
        visibility += saturate((10 - screenspaceRadius) / 100) * 0.5;

        // 中心ピクセル自身をサンプリングしないための最小距離
        const lpfloat minS = pixelTooCloseThreshold / screenspaceRadius;

        for (lpfloat slice = 0; slice < sliceCount; slice++)
        {
            const lpfloat sliceK = (slice + noiseSlice) / sliceCount;
            // 論文 lines 5, 6
            const lpfloat phi = sliceK * XE_GTAO_PI;
            const lpfloat cosPhi = cos(phi);
            const lpfloat sinPhi = sin(phi);
            lpfloat2 omega = lpfloat2(cosPhi, -sinPhi);

            // スクリーン単位(ピクセル)へ変換
            omega *= screenspaceRadius;

            // 論文 line 8
            const lpfloat3 directionVec = lpfloat3(cosPhi, sinPhi, 0);

            // 論文 line 9
            const lpfloat3 orthoDirectionVec = directionVec - (dot(directionVec, viewVec) * viewVec);

            // 論文 line 10: directionVec と viewVec に直交する軸(projectedNormal の定義に使う)
            const lpfloat3 axisVec = normalize(cross(orthoDirectionVec, viewVec));

            // 論文 line 11
            const lpfloat3 projectedNormalVec = viewspaceNormal - axisVec * dot(viewspaceNormal, axisVec);

            // 論文 line 13
            const lpfloat signNorm = (lpfloat)sign(dot(orthoDirectionVec, projectedNormalVec));

            // 論文 line 14
            lpfloat projectedNormalVecLength = length(projectedNormalVec);
            const lpfloat cosNorm = saturate(dot(projectedNormalVec, viewVec) / projectedNormalVecLength);

            // 論文 line 15
            const lpfloat n = signNorm * XeGTAO_FastACos(cosNorm);

            // 地平線下にあるため、-1 でなく法線基準の低ウェイト目標を使う
            const lpfloat lowHorizonCos0 = cos(n + XE_GTAO_PI_HALF);
            const lpfloat lowHorizonCos1 = cos(n - XE_GTAO_PI_HALF);

            // 論文 lines 17, 18('side' ループを手動アンロール)
            lpfloat horizonCos0 = lowHorizonCos0;
            lpfloat horizonCos1 = lowHorizonCos1;

            for (lpfloat stepIndex = 0; stepIndex < stepsPerSlice; stepIndex++)
            {
                // R1 シーケンス(http://extremelearning.com.au/unreasonable-effectiveness-of-quasirandom-sequences/)
                const lpfloat stepBaseNoise = lpfloat(slice + stepIndex * stepsPerSlice) * 0.6180339887498948482;
                const lpfloat stepNoise = frac(noiseSample + stepBaseNoise);

                // 論文 line 20 の近似 + ノイズ
                lpfloat s = (stepIndex + stepNoise) / stepsPerSlice;

                // 分布の追加調整
                s = (lpfloat)pow(s, sampleDistributionPower);

                // 中心ピクセルのサンプリングを避ける
                s += minS;

                // 論文 lines 21-22 の近似(アンロール)
                lpfloat2 sampleOffset = s * omega;

                const lpfloat sampleOffsetLength = length(sampleOffset);

                // point-clamp サンプラであること(linear だと同一 MIP 内の隣接深度が補間され破綻する)
                const lpfloat mipLevel = (lpfloat)clamp(log2(sampleOffsetLength) - consts.DepthMIPSamplingOffset, 0, XE_GTAO_DEPTH_MIP_LEVELS);

                // ピクセル中心へスナップ(方向計算の正確さのため)
                sampleOffset = round(sampleOffset) * (lpfloat2)consts.ViewportPixelSize;

                const float2 sampleScreenPos0 = normalizedScreenPos + sampleOffset;
                const float SZ0 = sourceViewspaceDepth.SampleLevel(depthSampler, sampleScreenPos0, mipLevel);
                const float3 samplePos0 = XeGTAO_ComputeViewspacePosition(sampleScreenPos0, SZ0, consts);

                const float2 sampleScreenPos1 = normalizedScreenPos - sampleOffset;
                const float SZ1 = sourceViewspaceDepth.SampleLevel(depthSampler, sampleScreenPos1, mipLevel);
                const float3 samplePos1 = XeGTAO_ComputeViewspacePosition(sampleScreenPos1, SZ1, consts);

                const float3 sampleDelta0 = samplePos0 - pixCenterPos;
                const float3 sampleDelta1 = samplePos1 - pixCenterPos;
                const lpfloat sampleDist0 = (lpfloat)length(sampleDelta0);
                const lpfloat sampleDist1 = (lpfloat)length(sampleDelta1);

                // 論文 lines 23, 24 の近似(アンロール)
                const lpfloat3 sampleHorizonVec0 = (lpfloat3)(sampleDelta0 / sampleDist0);
                const lpfloat3 sampleHorizonVec1 = (lpfloat3)(sampleDelta1 / sampleDist1);

                // 半径外のサンプルは falloff range で滑らかに棄却("4.3 Implementation details, Bounding the sampling area" の変形)。
                // 中心より奥のサンプルを早めに棄却する thickness ヒューリスティック込み。
                const lpfloat falloffBase0 = length(lpfloat3(sampleDelta0.x, sampleDelta0.y, sampleDelta0.z * (1 + thinOccluderCompensation)));
                const lpfloat falloffBase1 = length(lpfloat3(sampleDelta1.x, sampleDelta1.y, sampleDelta1.z * (1 + thinOccluderCompensation)));
                const lpfloat weight0 = saturate(falloffBase0 * falloffMul + falloffAdd);
                const lpfloat weight1 = saturate(falloffBase1 * falloffMul + falloffAdd);

                // サンプルの地平線 cos
                lpfloat shc0 = (lpfloat)dot(sampleHorizonVec0, viewVec);
                lpfloat shc1 = (lpfloat)dot(sampleHorizonVec1, viewVec);

                // 不要なサンプルの棄却
                shc0 = lerp(lowHorizonCos0, shc0, weight0);
                shc1 = lerp(lowHorizonCos1, shc1, weight1);

                // thickness ヒューリスティックは無効のバージョン(オリジナルの既定)
                horizonCos0 = max(horizonCos0, shc0);
                horizonCos1 = max(horizonCos1, shc1);
            }

            // 高い傾斜でのわずかな過剰暗化への補正(オリジナルの fudge)
            projectedNormalVecLength = lerp(projectedNormalVecLength, 1, 0.05);

            // 論文 line ~27(アンロール)
            const lpfloat h0 = -XeGTAO_FastACos(horizonCos1);
            const lpfloat h1 = XeGTAO_FastACos(horizonCos0);
            const lpfloat iarc0 = (cosNorm + 2.0 * h0 * sin(n) - cos(2.0 * h0 - n)) / 4.0;
            const lpfloat iarc1 = (cosNorm + 2.0 * h1 * sin(n) - cos(2.0 * h1 - n)) / 4.0;
            const lpfloat localVisibility = projectedNormalVecLength * (iarc0 + iarc1);
            visibility += localVisibility;
        }
        visibility /= sliceCount;
        visibility = pow(visibility, (lpfloat)consts.FinalValuePower);
        visibility = max(0.03, visibility); // 完全遮蔽は不許可(ピクセルが可視である以上意味を成さないため)
    }

    XeGTAO_OutputWorkingTerm(pixCoord, visibility, outWorkingAOTerm);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// 深度プリフィルタ

// 重み付き平均の深度フィルタ
lpfloat XeGTAO_DepthMIPFilter(lpfloat depth0, lpfloat depth1, lpfloat depth2, lpfloat depth3, const GtaoConstants consts)
{
    const lpfloat maxDepth = max(max(depth0, depth1), max(depth2, depth3));

    const lpfloat depthRangeScaleFactor = 0.75; // 経験値
    const lpfloat effectRadius = depthRangeScaleFactor * (lpfloat)consts.EffectRadius * (lpfloat)consts.RadiusMultiplier;
    const lpfloat falloffRange = (lpfloat)consts.EffectFalloffRange * effectRadius;
    const lpfloat falloffFrom = effectRadius * (1.0 - (lpfloat)consts.EffectFalloffRange);
    const lpfloat falloffMul = -1.0 / falloffRange;
    const lpfloat falloffAdd = falloffFrom / falloffRange + 1.0;

    const lpfloat weight0 = saturate((maxDepth - depth0) * falloffMul + falloffAdd);
    const lpfloat weight1 = saturate((maxDepth - depth1) * falloffMul + falloffAdd);
    const lpfloat weight2 = saturate((maxDepth - depth2) * falloffMul + falloffAdd);
    const lpfloat weight3 = saturate((maxDepth - depth3) * falloffMul + falloffAdd);

    const lpfloat weightSum = weight0 + weight1 + weight2 + weight3;
    return (weight0 * depth0 + weight1 * depth1 + weight2 * depth2 + weight3 * depth3) / weightSum;
}

// 非線形深度変換を行う場合の適所でもある(巨大な屋外環境等)。R16F 格納のため fp16 上限でクランプする。
lpfloat XeGTAO_ClampDepth(float depth)
{
    return (lpfloat)clamp(depth, 0.0, 65504.0);
}

groupshared lpfloat g_scratchDepths[8][8];

// NDC 深度から view 空間深度の MIP チェーン(5 段)を 16x16 タイル単位で生成する。
// numthreads(8,8) 固定・1 スレッドが 2x2 を処理するため、Dispatch は ((w+15)/16, (h+15)/16)。
public void XeGTAO_PrefilterDepths16x16(uint2 dispatchThreadID, uint2 groupThreadID, const GtaoConstants consts,
    Texture2D<float> sourceNDCDepth, SamplerState depthSampler,
    RWTexture2D<lpfloat> outDepth0, RWTexture2D<lpfloat> outDepth1, RWTexture2D<lpfloat> outDepth2,
    RWTexture2D<lpfloat> outDepth3, RWTexture2D<lpfloat> outDepth4)
{
    // MIP 0
    const uint2 baseCoord = dispatchThreadID;
    const uint2 pixCoord = baseCoord * 2;
    const float4 depths4 = sourceNDCDepth.GatherRed(depthSampler, float2(pixCoord) * consts.ViewportPixelSize, int2(1, 1));
    const lpfloat depth0 = XeGTAO_ClampDepth(XeGTAO_ScreenSpaceToViewSpaceDepth(depths4.w, consts));
    const lpfloat depth1 = XeGTAO_ClampDepth(XeGTAO_ScreenSpaceToViewSpaceDepth(depths4.z, consts));
    const lpfloat depth2 = XeGTAO_ClampDepth(XeGTAO_ScreenSpaceToViewSpaceDepth(depths4.x, consts));
    const lpfloat depth3 = XeGTAO_ClampDepth(XeGTAO_ScreenSpaceToViewSpaceDepth(depths4.y, consts));
    outDepth0[pixCoord + uint2(0, 0)] = depth0;
    outDepth0[pixCoord + uint2(1, 0)] = depth1;
    outDepth0[pixCoord + uint2(0, 1)] = depth2;
    outDepth0[pixCoord + uint2(1, 1)] = depth3;

    // MIP 1
    const lpfloat dm1 = XeGTAO_DepthMIPFilter(depth0, depth1, depth2, depth3, consts);
    outDepth1[baseCoord] = dm1;
    g_scratchDepths[groupThreadID.x][groupThreadID.y] = dm1;

    GroupMemoryBarrierWithGroupSync();

    // MIP 2
    [branch]
    if (all((groupThreadID.xy % 2) == 0))
    {
        const lpfloat inTL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 0];
        const lpfloat inTR = g_scratchDepths[groupThreadID.x + 1][groupThreadID.y + 0];
        const lpfloat inBL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 1];
        const lpfloat inBR = g_scratchDepths[groupThreadID.x + 1][groupThreadID.y + 1];

        const lpfloat dm2 = XeGTAO_DepthMIPFilter(inTL, inTR, inBL, inBR, consts);
        outDepth2[baseCoord / 2] = dm2;
        g_scratchDepths[groupThreadID.x][groupThreadID.y] = dm2;
    }

    GroupMemoryBarrierWithGroupSync();

    // MIP 3
    [branch]
    if (all((groupThreadID.xy % 4) == 0))
    {
        const lpfloat inTL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 0];
        const lpfloat inTR = g_scratchDepths[groupThreadID.x + 2][groupThreadID.y + 0];
        const lpfloat inBL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 2];
        const lpfloat inBR = g_scratchDepths[groupThreadID.x + 2][groupThreadID.y + 2];

        const lpfloat dm3 = XeGTAO_DepthMIPFilter(inTL, inTR, inBL, inBR, consts);
        outDepth3[baseCoord / 4] = dm3;
        g_scratchDepths[groupThreadID.x][groupThreadID.y] = dm3;
    }

    GroupMemoryBarrierWithGroupSync();

    // MIP 4
    [branch]
    if (all((groupThreadID.xy % 8) == 0))
    {
        const lpfloat inTL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 0];
        const lpfloat inTR = g_scratchDepths[groupThreadID.x + 4][groupThreadID.y + 0];
        const lpfloat inBL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 4];
        const lpfloat inBR = g_scratchDepths[groupThreadID.x + 4][groupThreadID.y + 4];

        const lpfloat dm4 = XeGTAO_DepthMIPFilter(inTL, inTR, inBL, inBR, consts);
        outDepth4[baseCoord / 8] = dm4;
    }
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// デノイズ(エッジ考慮のマルチパス空間フィルタ)

// ベントノーマル未使用のため AO term は可視率のみ。
typealias AOTermType = lpfloat;

void XeGTAO_AddSample(AOTermType ssaoValue, lpfloat edgeValue, inout AOTermType sum, inout lpfloat sumWeight)
{
    const lpfloat weight = edgeValue;
    sum += weight * ssaoValue;
    sumWeight += weight;
}

void XeGTAO_Output(uint2 pixCoord, RWTexture2D<uint> outputTexture, AOTermType outputValue, bool finalApply)
{
    outputValue *= finalApply ? XE_GTAO_OCCLUSION_TERM_SCALE : 1.0;
    outputTexture[pixCoord] = uint(saturate(outputValue) * 255.0 + 0.5);
}

void XeGTAO_DecodeGatherPartial(const uint4 packedValue, out AOTermType outDecoded[4])
{
    for (int i = 0; i < 4; i++)
    {
        outDecoded[i] = lpfloat(packedValue[i]) / 255.0;
    }
}

// 2 水平ピクセルを同時に処理する(パフォーマンス最適化)。pixCoordBase は必ず偶数 x。
// Dispatch は ((w + NUMTHREADS_X*2 - 1) / (NUMTHREADS_X*2), (h + NUMTHREADS_Y - 1) / NUMTHREADS_Y)。
public void XeGTAO_Denoise(const uint2 pixCoordBase, const GtaoConstants consts,
    Texture2D<uint> sourceAOTerm, Texture2D<lpfloat> sourceEdges, SamplerState texSampler,
    RWTexture2D<uint> outputTexture, bool finalApply)
{
    const lpfloat blurAmount = finalApply ? (lpfloat)consts.DenoiseBlurBeta : ((lpfloat)consts.DenoiseBlurBeta / 5.0);
    const lpfloat diagWeight = 0.85 * 0.5;

    AOTermType aoTerm[2]; // pixCoordBase と pixCoordBase + (1, 0) の 2 ピクセル分
    lpfloat4 edgesC_LRTB[2];
    lpfloat weightTL[2];
    lpfloat weightTR[2];
    lpfloat weightBL[2];
    lpfloat weightBR[2];

    // エッジと可視率のクアッドを gather(後で使う)
    const float2 gatherCenter = float2(pixCoordBase) * consts.ViewportPixelSize;
    const lpfloat4 edgesQ0 = sourceEdges.GatherRed(texSampler, gatherCenter, int2(0, 0));
    const lpfloat4 edgesQ1 = sourceEdges.GatherRed(texSampler, gatherCenter, int2(2, 0));
    const lpfloat4 edgesQ2 = sourceEdges.GatherRed(texSampler, gatherCenter, int2(1, 2));

    AOTermType visQ0[4];
    XeGTAO_DecodeGatherPartial(sourceAOTerm.GatherRed(texSampler, gatherCenter, int2(0, 0)), visQ0);
    AOTermType visQ1[4];
    XeGTAO_DecodeGatherPartial(sourceAOTerm.GatherRed(texSampler, gatherCenter, int2(2, 0)), visQ1);
    AOTermType visQ2[4];
    XeGTAO_DecodeGatherPartial(sourceAOTerm.GatherRed(texSampler, gatherCenter, int2(0, 2)), visQ2);
    AOTermType visQ3[4];
    XeGTAO_DecodeGatherPartial(sourceAOTerm.GatherRed(texSampler, gatherCenter, int2(2, 2)), visQ3);

    for (int side = 0; side < 2; side++)
    {
        const int2 pixCoord = int2(pixCoordBase.x + side, pixCoordBase.y);

        const lpfloat4 edgesL_LRTB = XeGTAO_UnpackEdges((side == 0) ? edgesQ0.x : edgesQ0.y);
        const lpfloat4 edgesT_LRTB = XeGTAO_UnpackEdges((side == 0) ? edgesQ0.z : edgesQ1.w);
        const lpfloat4 edgesR_LRTB = XeGTAO_UnpackEdges((side == 0) ? edgesQ1.x : edgesQ1.y);
        const lpfloat4 edgesB_LRTB = XeGTAO_UnpackEdges((side == 0) ? edgesQ2.w : edgesQ2.z);

        edgesC_LRTB[side] = XeGTAO_UnpackEdges((side == 0) ? edgesQ0.y : edgesQ1.x);

        // エッジは完全対称ではない(右ピクセルの左エッジと左ピクセルの右エッジは多数派では一致するが保証されない)。
        // ここで対称性を強制し、わずかにシャープなブラーにする(TAA と相性が良い)。
        edgesC_LRTB[side] *= lpfloat4(edgesL_LRTB.y, edgesR_LRTB.x, edgesT_LRTB.w, edgesB_LRTB.z);

        // 3-4 辺がエッジの場合に近傍から少量の AO 漏れを許す(空間・時間両方のエイリアシングを低減)
        const lpfloat leakThreshold = 2.5;
        const lpfloat leakStrength = 0.5;
        const lpfloat edginess = (saturate(4.0 - leakThreshold - dot(edgesC_LRTB[side], lpfloat4(1, 1, 1, 1))) / (4 - leakThreshold)) * leakStrength;
        edgesC_LRTB[side] = saturate(edgesC_LRTB[side] + edginess);

        // 対角用(第 1・第 2 パスで使用)
        weightTL[side] = diagWeight * (edgesC_LRTB[side].x * edgesL_LRTB.z + edgesC_LRTB[side].z * edgesT_LRTB.x);
        weightTR[side] = diagWeight * (edgesC_LRTB[side].z * edgesT_LRTB.y + edgesC_LRTB[side].y * edgesR_LRTB.z);
        weightBL[side] = diagWeight * (edgesC_LRTB[side].w * edgesB_LRTB.x + edgesC_LRTB[side].x * edgesL_LRTB.w);
        weightBR[side] = diagWeight * (edgesC_LRTB[side].y * edgesR_LRTB.w + edgesC_LRTB[side].w * edgesB_LRTB.y);

        // 第 1 パス
        const AOTermType ssaoValue = (side == 0) ? visQ0[1] : visQ1[0];
        const AOTermType ssaoValueL = (side == 0) ? visQ0[0] : visQ0[1];
        const AOTermType ssaoValueT = (side == 0) ? visQ0[2] : visQ1[3];
        const AOTermType ssaoValueR = (side == 0) ? visQ1[0] : visQ1[1];
        const AOTermType ssaoValueB = (side == 0) ? visQ2[2] : visQ3[3];
        const AOTermType ssaoValueTL = (side == 0) ? visQ0[3] : visQ0[2];
        const AOTermType ssaoValueBR = (side == 0) ? visQ3[3] : visQ3[2];
        const AOTermType ssaoValueTR = (side == 0) ? visQ1[3] : visQ1[2];
        const AOTermType ssaoValueBL = (side == 0) ? visQ2[3] : visQ2[2];

        lpfloat sumWeight = blurAmount;
        AOTermType sum = ssaoValue * sumWeight;

        XeGTAO_AddSample(ssaoValueL, edgesC_LRTB[side].x, sum, sumWeight);
        XeGTAO_AddSample(ssaoValueR, edgesC_LRTB[side].y, sum, sumWeight);
        XeGTAO_AddSample(ssaoValueT, edgesC_LRTB[side].z, sum, sumWeight);
        XeGTAO_AddSample(ssaoValueB, edgesC_LRTB[side].w, sum, sumWeight);

        XeGTAO_AddSample(ssaoValueTL, weightTL[side], sum, sumWeight);
        XeGTAO_AddSample(ssaoValueTR, weightTR[side], sum, sumWeight);
        XeGTAO_AddSample(ssaoValueBL, weightBL[side], sum, sumWeight);
        XeGTAO_AddSample(ssaoValueBR, weightBR[side], sum, sumWeight);

        aoTerm[side] = sum / sumWeight;

        XeGTAO_Output(uint2(pixCoord), outputTexture, aoTerm[side], finalApply);
    }
}
