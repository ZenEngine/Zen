// SPDX-FileCopyrightText: Copyright (c) 2020 Epic Games, Inc.
// SPDX-License-Identifier: MIT

// 多重散乱 LUT 生成 CS(論文の Ψ_ms)。各テクセル = (太陽天頂角, 高度)。
// 1 テクセルにつき 64 方向(8x8)を Z スレッドで積分し、groupshared で合算する。
// Dispatch は (res, res, 1)。出力想定: 32x32 RGBA16F。
import ZnShaders.SkyAtmosphere.Common;

// パス定数(b2)。C++ は生成ミラー(.g.h の gSkyMultiScatteringConstantsCB)を充填し SetPassConstants で供給する。
struct SkyMultiScatteringLutPassConstants
{
    SkyAtmosphereConstants atmosphere;
    uint transmittanceLutIndex; // 透過率 LUT の SRV
    uint outputUavIndex;        // 出力 RWTexture2D<float4> の UAV
    uint pad0;                  // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<SkyMultiScatteringLutPassConstants> gSkyMultiScatteringConstants : register(b2);

groupshared float3 sMultiScatAs1[64];
groupshared float3 sL[64];

[numthreads(1, 1, 64)]
[shader("compute")]
void CsSkyMultiScatteringLut(uint3 threadId : SV_DispatchThreadID)
{
    const SkyAtmosphereConstants constants = gSkyMultiScatteringConstants.atmosphere;
    const float lutRes = constants.multiScatteringLutRes;

    const float2 pixPos = float2(threadId.xy) + 0.5;
    float2 uv = pixPos / lutRes;
    uv = float2(FromSubUvsToUnit(uv.x, lutRes), FromSubUvsToUnit(uv.y, lutRes));

    const AtmosphereParameters atmosphere = GetAtmosphereParameters(constants);

    const float cosSunZenithAngle = uv.x * 2.0 - 1.0;
    const float3 sunDir = float3(0.0, sqrt(saturate(1.0 - cosSunZenithAngle * cosSunZenithAngle)), cosSunZenithAngle);
    // PLANET_RADIUS_OFFSET 分を加味して有効レンジ内の高度にする。
    const float viewHeight = atmosphere.BottomRadius + saturate(uv.y + PLANET_RADIUS_OFFSET) * (atmosphere.TopRadius - atmosphere.BottomRadius - PLANET_RADIUS_OFFSET);

    const float3 worldPos = float3(0.0, 0.0, viewHeight);
    float3 worldDir = float3(0.0, 0.0, 1.0);

    DescriptorHandle<Texture2D<float4>> transmittanceHandle = (DescriptorHandle<Texture2D<float4>>)gSkyMultiScatteringConstants.transmittanceLutIndex;
    Texture2D<float4> transmittanceLut = transmittanceHandle;

    SkyIntegrationSettings settings;
    settings.ground = true;
    settings.sampleCountIni = 20.0; // 精度確保のため最低限このステップ数が必要
    settings.variableSampleCount = false;
    settings.mieRayPhase = false;
    settings.tMaxMax = 9000000.0;
    settings.globalL = 1.0; // イルミナンス 1 に対する伝達関数として構築する
    settings.multiScatLutIndex = kInvalidResourceIndex;
    settings.rayMarchMinMaxSpp = constants.rayMarchMinMaxSpp;
    settings.multiScatteringLutRes = lutRes;

    const float sphereSolidAngle = 4.0 * PI;
    const float isotropicPhase = 1.0 / sphereSolidAngle;

    // 球面 64 方向(8x8 の均等分布)のうち、この Z スレッドが担当する 1 方向を積分する。
    const uint sqrtSampleCount = 8;
    const float sqrtSample = float(sqrtSampleCount);
    const float i = 0.5 + float(threadId.z / sqrtSampleCount);
    const float j = 0.5 + float(threadId.z - (threadId.z / sqrtSampleCount) * sqrtSampleCount);
    {
        const float randA = i / sqrtSample;
        const float randB = j / sqrtSample;
        const float theta = 2.0 * PI * randA;
        const float phi = acos(1.0 - 2.0 * randB); // 球面上の一様分布
        const float cosPhi = cos(phi);
        const float sinPhi = sin(phi);
        const float cosTheta = cos(theta);
        const float sinTheta = sin(theta);
        worldDir.x = cosTheta * sinPhi;
        worldDir.y = sinTheta * sinPhi;
        worldDir.z = cosPhi;
        const SingleScatteringResult result = IntegrateScatteredLuminance(worldPos, worldDir, sunDir, atmosphere, transmittanceLut, settings);

        sMultiScatAs1[threadId.z] = result.multiScatAs1 * sphereSolidAngle / (sqrtSample * sqrtSample);
        sL[threadId.z] = result.L * sphereSolidAngle / (sqrtSample * sqrtSample);
    }

    GroupMemoryBarrierWithGroupSync();

    // 64 → 1 のツリーリダクション。
    if (threadId.z < 32)
    {
        sMultiScatAs1[threadId.z] += sMultiScatAs1[threadId.z + 32];
        sL[threadId.z] += sL[threadId.z + 32];
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadId.z < 16)
    {
        sMultiScatAs1[threadId.z] += sMultiScatAs1[threadId.z + 16];
        sL[threadId.z] += sL[threadId.z + 16];
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadId.z < 8)
    {
        sMultiScatAs1[threadId.z] += sMultiScatAs1[threadId.z + 8];
        sL[threadId.z] += sL[threadId.z + 8];
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadId.z < 4)
    {
        sMultiScatAs1[threadId.z] += sMultiScatAs1[threadId.z + 4];
        sL[threadId.z] += sL[threadId.z + 4];
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadId.z < 2)
    {
        sMultiScatAs1[threadId.z] += sMultiScatAs1[threadId.z + 2];
        sL[threadId.z] += sL[threadId.z + 2];
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadId.z < 1)
    {
        sMultiScatAs1[threadId.z] += sMultiScatAs1[threadId.z + 1];
        sL[threadId.z] += sL[threadId.z + 1];
    }
    GroupMemoryBarrierWithGroupSync();
    if (threadId.z > 0)
    {
        return;
    }

    const float3 multiScatAs1 = sMultiScatAs1[0] * isotropicPhase;      // 論文 Equation 7: f_ms
    const float3 inScatteredLuminance = sL[0] * isotropicPhase;         // 論文 Equation 5: L_2ndOrder

    // 全散乱次数の寄与は等比級数の和 1/(1-r) で表せる(論文 Equation 10: Ψ_ms)。
    const float3 r = multiScatAs1;
    const float3 sumOfAllMultiScatteringEventsContribution = 1.0 / (1.0 - r);
    const float3 L = inScatteredLuminance * sumOfAllMultiScatteringEventsContribution;

    DescriptorHandle<RWTexture2D<float4>> outputHandle = (DescriptorHandle<RWTexture2D<float4>>)gSkyMultiScatteringConstants.outputUavIndex;
    RWTexture2D<float4> output = outputHandle;
    output[threadId.xy] = float4(constants.multipleScatteringFactor * L, 1.0);
}
