// SPDX-FileCopyrightText: Copyright (c) 2020 Epic Games, Inc.
// SPDX-License-Identifier: MIT

// 透過率 LUT 生成 CS。各テクセル = (高度, 天頂角) から大気上端方向への透過率。
// 出力想定: 256x64 RGBA16F(サイズは SkyAtmosphereConstants.transmittanceLutSize)。
import ZnShaders.SkyAtmosphere.Common;

// パス定数(b2)。C++ は生成ミラー(.g.h の gSkyTransmittanceConstantsCB)を充填し SetPassConstants で供給する。
struct SkyTransmittanceLutPassConstants
{
    SkyAtmosphereConstants atmosphere;
    uint outputUavIndex; // 出力 RWTexture2D<float4> の UAV
    uint pad0;           // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
    uint pad2;
};
ConstantBuffer<SkyTransmittanceLutPassConstants> gSkyTransmittanceConstants : register(b2);

// 注意: ZenShaderBuild のエントリ発見は [shader(...)] の直後に関数シグネチャが来る前提のため、
// [numthreads] を先に書くこと(他の Sky*.slang も同様)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsSkyTransmittanceLut(uint3 threadId : SV_DispatchThreadID)
{
    const SkyAtmosphereConstants constants = gSkyTransmittanceConstants.atmosphere;
    const uint2 lutSize = uint2(constants.transmittanceLutSize);
    if (any(threadId.xy >= lutSize))
    {
        return;
    }

    const AtmosphereParameters atmosphere = GetAtmosphereParameters(constants);

    // テクセル中心の uv から LUT パラメータ(高度・天頂角)を復元する。
    const float2 uv = (float2(threadId.xy) + 0.5) / constants.transmittanceLutSize;
    float viewHeight;
    float viewZenithCosAngle;
    UvToLutTransmittanceParams(atmosphere, viewHeight, viewZenithCosAngle, uv);

    const float3 worldPos = float3(0.0, 0.0, viewHeight);
    const float3 worldDir = float3(0.0, sqrt(1.0 - viewZenithCosAngle * viewZenithCosAngle), viewZenithCosAngle);

    // 10 サンプルまで減らせるがエネルギー損失が見え始めるため 40。
    const float sampleCount = 40.0;
    const float3 transmittance = exp(-IntegrateOpticalDepth(worldPos, worldDir, atmosphere, sampleCount));

    DescriptorHandle<RWTexture2D<float4>> outputHandle = (DescriptorHandle<RWTexture2D<float4>>)gSkyTransmittanceConstants.outputUavIndex;
    RWTexture2D<float4> output = outputHandle;
    output[threadId.xy] = float4(transmittance, 1.0);
}
