// SPDX-FileCopyrightText: Copyright (c) 2020 Epic Games, Inc.
// SPDX-License-Identifier: MIT

// エアリアルパースペクティブ 3D LUT 生成 CS。カメラ錐台を 32^3 のフロクセルに切り、
// 各スライス深度までの散乱(rgb)と不透明度(a = 1 - 透過率)を焼き込む。
// 元実装は PS + GS で 3D テクスチャのスライスへ描画していたが、CS の RWTexture3D 直書きに置き換えた。
import ZnShaders.SkyAtmosphere.Common;

// パス定数(b2)。C++ は生成ミラー(.g.h の gSkyAerialPerspectiveConstantsCB)を充填し SetPassConstants で供給する。
struct SkyAerialPerspectiveLutPassConstants
{
    SkyAtmosphereConstants atmosphere;
    uint transmittanceLutIndex;   // 透過率 LUT の SRV
    uint multiScatteringLutIndex; // 多重散乱 LUT の SRV(kInvalidResourceIndex で無効)
    uint outputUavIndex;          // 出力 RWTexture3D<float4> の UAV(32x32x32)
    uint pad0;                    // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
};
ConstantBuffer<SkyAerialPerspectiveLutPassConstants> gSkyAerialPerspectiveConstants : register(b2);

[numthreads(4, 4, 4)]
[shader("compute")]
void CsSkyAerialPerspectiveLut(uint3 threadId : SV_DispatchThreadID)
{
    if (any(threadId >= uint3(kApVolumeResolution, kApVolumeResolution, kApVolumeResolution)))
    {
        return;
    }

    const SkyAtmosphereConstants constants = gSkyAerialPerspectiveConstants.atmosphere;
    const AtmosphereParameters atmosphere = GetAtmosphereParameters(constants);

    DescriptorHandle<RWTexture3D<float4>> outputHandle = (DescriptorHandle<RWTexture3D<float4>>)gSkyAerialPerspectiveConstants.outputUavIndex;
    RWTexture3D<float4> output = outputHandle;

    // フロクセルの xy はスクリーン uv に対応する。視線方向は「遠くの」逆射影点とカメラの差から
    // 復元する(近い点では fp32 丸めが差分を支配する。kSkyRayDirectionDepth 参照)。
    const float2 uv = (float2(threadId.xy) + 0.5) / float(kApVolumeResolution);
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float3 worldDir = normalize(SkyUnprojectClip(constants, float3(ndc, kSkyRayDirectionDepth)) - constants.cameraPosKm);

    // 地表ぴったりのカメラで積分区間が消えないようクランプ(他パスと一致させること)。
    const float3 camPos = GetClampedCameraPosKm(constants);
    const float3 sunDir = constants.sunDirection;

    // スライス → 深度(2 乗分布で近距離に解像度を集める)。
    float slice = (float(threadId.z) + 0.5) / AP_SLICE_COUNT;
    slice *= slice;
    slice *= AP_SLICE_COUNT;

    float3 worldPos = camPos;
    float tMax = AerialPerspectiveSliceToDepth(slice);
    float3 newWorldPos = worldPos + tMax * worldDir;

    // フロクセルが地面より下なら地表上に押し出す(境界近くの大きなボクセルのアーティファクト対策)。
    float viewHeight = length(newWorldPos);
    if (viewHeight <= (atmosphere.BottomRadius + PLANET_RADIUS_OFFSET))
    {
        newWorldPos = normalize(newWorldPos) * (atmosphere.BottomRadius + PLANET_RADIUS_OFFSET + 0.001);
        worldDir = normalize(newWorldPos - camPos);
        tMax = length(newWorldPos - camPos);
    }
    float tMaxMax = tMax;

    // カメラが大気圏外なら開始点を大気上端へ移動する。
    viewHeight = length(worldPos);
    if (viewHeight >= atmosphere.TopRadius)
    {
        const float3 prevWorldPos = worldPos;
        if (!MoveToTopAtmosphere(worldPos, worldDir, atmosphere.TopRadius))
        {
            // 大気と交差しないレイ。
            output[threadId] = float4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        const float lengthToAtmosphere = length(prevWorldPos - worldPos);
        if (tMaxMax < lengthToAtmosphere)
        {
            // このフロクセルは大気内に届いていない。
            output[threadId] = float4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        // 開始点を動かした分だけマーチ距離を詰める。
        tMaxMax = max(0.0, tMaxMax - lengthToAtmosphere);
    }

    DescriptorHandle<Texture2D<float4>> transmittanceHandle = (DescriptorHandle<Texture2D<float4>>)gSkyAerialPerspectiveConstants.transmittanceLutIndex;
    Texture2D<float4> transmittanceLut = transmittanceHandle;

    SkyIntegrationSettings settings;
    settings.ground = false;
    settings.sampleCountIni = max(1.0, float(threadId.z + 1) * 2.0); // 奥のスライスほどサンプルを増やす
    settings.variableSampleCount = false;
    settings.mieRayPhase = true;
    settings.tMaxMax = tMaxMax;
    settings.globalL = constants.sunIlluminance;
    settings.multiScatLutIndex = gSkyAerialPerspectiveConstants.multiScatteringLutIndex;
    settings.rayMarchMinMaxSpp = constants.rayMarchMinMaxSpp;
    settings.multiScatteringLutRes = constants.multiScatteringLutRes;

    const SingleScatteringResult ss = IntegrateScatteredLuminance(worldPos, worldDir, sunDir, atmosphere, transmittanceLut, settings);

    const float transmittance = Mean(ss.transmittance);
    output[threadId] = float4(ss.L, 1.0 - transmittance);
}
