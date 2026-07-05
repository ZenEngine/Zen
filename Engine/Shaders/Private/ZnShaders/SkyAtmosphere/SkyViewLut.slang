// SPDX-FileCopyrightText: Copyright (c) 2020 Epic Games, Inc.
// SPDX-License-Identifier: MIT

// SkyView LUT 生成 CS。カメラ高度における全天の輝度を経度/緯度パラメータ化で焼き込む。
// 出力想定: 192x108 RGBA16F(サイズは SkyAtmosphereConstants.skyViewLutSize)。
import ZnShaders.SkyAtmosphere.Common;

// パス定数(b2)。C++ は生成ミラー(.g.h の gSkyViewConstantsCB)を充填し SetPassConstants で供給する。
struct SkyViewLutPassConstants
{
    SkyAtmosphereConstants atmosphere;
    uint transmittanceLutIndex;   // 透過率 LUT の SRV
    uint multiScatteringLutIndex; // 多重散乱 LUT の SRV(kInvalidResourceIndex で無効)
    uint outputUavIndex;          // 出力 RWTexture2D<float4> の UAV
    uint pad0;                    // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
};
ConstantBuffer<SkyViewLutPassConstants> gSkyViewConstants : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSkyViewLut(uint3 threadId : SV_DispatchThreadID)
{
    const SkyAtmosphereConstants constants = gSkyViewConstants.atmosphere;
    const float2 lutSizeF = constants.skyViewLutSize;
    if (any(threadId.xy >= uint2(lutSizeF)))
    {
        return;
    }

    const AtmosphereParameters atmosphere = GetAtmosphereParameters(constants);

    const float2 pixPos = float2(threadId.xy) + 0.5;
    const float2 uv = pixPos / lutSizeF;

    // 地表ぴったりのカメラで積分区間が消えないようクランプ(SkyRayMarching 側と一致させること)。
    float3 worldPos = GetClampedCameraPosKm(constants);
    const float viewHeight = length(worldPos);

    float viewZenithCosAngle;
    float lightViewCosAngle;
    UvToSkyViewLutParams(atmosphere, viewZenithCosAngle, lightViewCosAngle, viewHeight, uv, lutSizeF);

    // 太陽方向をローカル基準系(天頂 = +Z)へ持ち替える。
    float3 sunDir;
    {
        const float3 upVector = worldPos / viewHeight;
        const float sunZenithCosAngle = dot(upVector, constants.sunDirection);
        sunDir = normalize(float3(sqrt(saturate(1.0 - sunZenithCosAngle * sunZenithCosAngle)), 0.0, sunZenithCosAngle));
    }

    worldPos = float3(0.0, 0.0, viewHeight);

    // saturate: 端のテクセルでは fp32 誤差で cos が ±1 をわずかに超え、sqrt(負) = NaN になる
    // (LUT の 1 列が NaN になり、空に方位角の楔状の黒が出る)。
    const float viewZenithSinAngle = sqrt(saturate(1.0 - viewZenithCosAngle * viewZenithCosAngle));
    float3 worldDir = float3(
        viewZenithSinAngle * lightViewCosAngle,
        viewZenithSinAngle * sqrt(saturate(1.0 - lightViewCosAngle * lightViewCosAngle)),
        viewZenithCosAngle);

    DescriptorHandle<RWTexture2D<float4>> outputHandle = (DescriptorHandle<RWTexture2D<float4>>)gSkyViewConstants.outputUavIndex;
    RWTexture2D<float4> output = outputHandle;

    if (!MoveToTopAtmosphere(worldPos, worldDir, atmosphere.TopRadius))
    {
        // 大気と交差しないレイ。
        output[threadId.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    DescriptorHandle<Texture2D<float4>> transmittanceHandle = (DescriptorHandle<Texture2D<float4>>)gSkyViewConstants.transmittanceLutIndex;
    Texture2D<float4> transmittanceLut = transmittanceHandle;

    SkyIntegrationSettings settings;
    settings.ground = false;
    settings.sampleCountIni = 30.0;
    settings.variableSampleCount = true;
    settings.mieRayPhase = true;
    settings.tMaxMax = 9000000.0;
    settings.globalL = constants.sunIlluminance;
    settings.multiScatLutIndex = gSkyViewConstants.multiScatteringLutIndex;
    settings.rayMarchMinMaxSpp = constants.rayMarchMinMaxSpp;
    settings.multiScatteringLutRes = constants.multiScatteringLutRes;

    const SingleScatteringResult ss = IntegrateScatteredLuminance(worldPos, worldDir, sunDir, atmosphere, transmittanceLut, settings);

    output[threadId.xy] = float4(ss.L, 1.0);
}
