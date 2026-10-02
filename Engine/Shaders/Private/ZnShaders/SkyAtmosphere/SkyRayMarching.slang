// SPDX-FileCopyrightText: Copyright (c) 2020 Epic Games, Inc.
// SPDX-License-Identifier: MIT

// スカイ最終描画パス。フルスクリーン三角形で深度を読み、大気の輝度を出力する。
// - kSkyFlagFastSky: 遠景(深度なし)ピクセルは SkyView LUT のサンプルで済ませる
// - kSkyFlagFastAerialPerspective: ジオメトリ手前の散乱を 3D LUT のサンプルで済ませる
// - フラグなし: フルレイマーチ(高品質・高コスト)
// 出力は float4(輝度, 1 - 平均透過率)。シーンへの合成は premultiplied alpha
// (SrcBlend = One, DestBlend = InvSrcAlpha)を想定する。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.SkyAtmosphere.Common;

// パス定数(b2)。C++ は生成ミラー(.g.h の gSkyRayMarchingConstantsCB)を充填し SetPassConstants で供給する。
struct SkyRayMarchingPassConstants
{
    SkyAtmosphereConstants atmosphere;
    uint transmittanceLutIndex;     // 透過率 LUT の SRV
    uint multiScatteringLutIndex;   // 多重散乱 LUT の SRV(kInvalidResourceIndex で無効)
    uint skyViewLutIndex;           // SkyView LUT の SRV(kSkyFlagFastSky 時に必須)
    uint aerialPerspectiveLutIndex; // エアリアルパースペクティブ 3D LUT の SRV(kSkyFlagFastAerialPerspective 時に必須)
    uint depthTextureIndex;         // シーン深度 SRV(R32_Float, reverse-Z)
    uint flags;                     // kSkyFlag* のビット和
    uint pad0;                      // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<SkyRayMarchingPassConstants> gSkyRayMarchingConstants : register(b2);

[shader("vertex")]
FullscreenVsOut VsSkyRayMarching(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsSkyRayMarching(FullscreenVsOut input) : SV_Target0
{
    const SkyAtmosphereConstants constants = gSkyRayMarchingConstants.atmosphere;
    const AtmosphereParameters atmosphere = GetAtmosphereParameters(constants);

    const float2 pixPos = input.position.xy;
    const float2 uv = pixPos / constants.screenResolution;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);

    // 視線方向は「遠くの」逆射影点とカメラの差から復元する。スカイ空間は座標が ~6360km と大きく、
    // 近い点(例: reverse-Z 0.5 ≈ near×2)では fp32 の丸め(~0.8m)が差分を支配して方向が壊れるため、
    // 視距離が丸め誤差より十分大きくなる深度(kSkyRayDirectionDepth)で逆射影する。
    // 開始点は地表ぴったりのカメラで積分区間が消えないようクランプ(LUT 生成側と一致させること)。
    float3 worldDir = normalize(SkyUnprojectClip(constants, float3(ndc, kSkyRayDirectionDepth)) - constants.cameraPosKm);
    float3 worldPos = GetClampedCameraPosKm(constants);

    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gSkyRayMarchingConstants.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    const float depth = depthTex.Load(int3(int2(pixPos), 0)).x;
    const bool isFar = depth <= 0.0; // reverse-Z: 0 = 遠平面 = ジオメトリ無し

    const float viewHeight = length(worldPos);
    float3 L = 0.0;

    const bool renderSunDisk = (gSkyRayMarchingConstants.flags & kSkyFlagRenderSunDisk) != 0;

    if ((gSkyRayMarchingConstants.flags & kSkyFlagFastSky) != 0 && viewHeight < atmosphere.TopRadius && isFar)
    {
        // 大気圏内かつ深度なし: SkyView LUT のサンプルだけで済ませる。
        const float3 upVector = normalize(worldPos);
        const float viewZenithCosAngle = dot(worldDir, upVector);

        // 視線が天頂/天底に近いと cross(up, dir) が退化して NaN になる(黒い楔のアーティファクト)。
        // その場合は任意の水平基準へフォールバックする(LUT の天頂行は全方位が収束するため値は影響しない)。
        const float3 sideRaw = cross(upVector, worldDir);
        const float sideLen = length(sideRaw);
        const float3 sideFallback = normalize(cross(upVector, abs(upVector.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0)));
        const float3 sideVector = sideLen > 0.0001 ? sideRaw / sideLen : sideFallback;
        const float3 forwardVector = normalize(cross(sideVector, upVector)); // 天頂と直交し太陽側を向く
        const float2 lightOnPlane = float2(dot(constants.sunDirection, forwardVector), dot(constants.sunDirection, sideVector));
        const float lightPlaneLen = length(lightOnPlane);
        const float lightViewCosAngle = lightPlaneLen > 0.0001 ? lightOnPlane.x / lightPlaneLen : 1.0;

        const bool intersectGround = RaySphereIntersectNearest(worldPos, worldDir, float3(0.0, 0.0, 0.0), atmosphere.BottomRadius) >= 0.0;

        float2 lutUv;
        SkyViewLutParamsToUv(atmosphere, intersectGround, viewZenithCosAngle, lightViewCosAngle, viewHeight, lutUv, constants.skyViewLutSize);

        DescriptorHandle<Texture2D<float4>> skyViewHandle = (DescriptorHandle<Texture2D<float4>>)gSkyRayMarchingConstants.skyViewLutIndex;
        Texture2D<float4> skyViewLut = skyViewHandle;

        float3 luminance = skyViewLut.SampleLevel(gSkyLinearClampSampler, lutUv, 0).rgb;
        if (renderSunDisk)
        {
            DescriptorHandle<Texture2D<float4>> sunTransmittanceHandle =
                (DescriptorHandle<Texture2D<float4>>)gSkyRayMarchingConstants.transmittanceLutIndex;
            Texture2D<float4> sunTransmittanceLut = sunTransmittanceHandle;
            luminance += GetSunLuminance(worldPos, worldDir, constants.sunDirection, atmosphere,
                constants.sunIlluminance, sunTransmittanceLut);
        }
        return float4(luminance, 1.0);
    }

    if ((gSkyRayMarchingConstants.flags & kSkyFlagFastSky) == 0 && isFar && renderSunDisk)
    {
        DescriptorHandle<Texture2D<float4>> sunTransmittanceHandle =
            (DescriptorHandle<Texture2D<float4>>)gSkyRayMarchingConstants.transmittanceLutIndex;
        Texture2D<float4> sunTransmittanceLut = sunTransmittanceHandle;
        L += GetSunLuminance(worldPos, worldDir, constants.sunDirection, atmosphere,
            constants.sunIlluminance, sunTransmittanceLut);
    }

    // 速い大気遠近はジオメトリのある画素だけ(深度 0 = 無限遠を逆射影すると w = 0 で割る = Inf/NaN)。空の画素は
    // 速い空を使わない構成(FastSky 無効・大気圏外のカメラ)でここへ来るので、下のレイマーチで描く。
    if ((gSkyRayMarchingConstants.flags & kSkyFlagFastAerialPerspective) != 0 && !isFar)
    {
        // ジオメトリまでの距離をスライスへ変換し、3D LUT をサンプルする。
        const float3 depthWorldPos = SkyUnprojectClip(constants, float3(ndc, depth));
        const float tDepth = length(depthWorldPos - worldPos);
        float slice = AerialPerspectiveDepthToSlice(tDepth);
        float weight = 1.0;
        if (slice < 0.5)
        {
            // 深度 0 で輝度・不透明度とも 0 へフェードさせる。
            weight = saturate(slice * 2.0);
            slice = 0.5;
        }
        const float w = sqrt(slice / AP_SLICE_COUNT); // 2 乗分布の逆変換

        DescriptorHandle<Texture3D<float4>> apHandle = (DescriptorHandle<Texture3D<float4>>)gSkyRayMarchingConstants.aerialPerspectiveLutIndex;
        Texture3D<float4> aerialPerspectiveLut = apHandle;

        const float4 ap = weight * aerialPerspectiveLut.SampleLevel(gSkyLinearClampSampler, float3(uv, w), 0);
        return float4(L + ap.rgb, ap.a);
    }

    // フルレイマーチ。開始点を大気上端へ移動する(上の分岐の後で行うことが重要)。
    if (!MoveToTopAtmosphere(worldPos, worldDir, atmosphere.TopRadius))
    {
        // 大気と交差しないレイ。
        return float4(L, 1.0);
    }

    // ジオメトリがあればそこまででマーチを打ち切る(worldPos は大気上端へ移動済み)。
    float tMaxMax = 9000000.0;
    if (!isFar)
    {
        const float3 depthWorldPos = SkyUnprojectClip(constants, float3(ndc, depth));
        tMaxMax = length(depthWorldPos - worldPos);
    }

    DescriptorHandle<Texture2D<float4>> transmittanceHandle = (DescriptorHandle<Texture2D<float4>>)gSkyRayMarchingConstants.transmittanceLutIndex;
    Texture2D<float4> transmittanceLut = transmittanceHandle;

    SkyIntegrationSettings settings;
    settings.ground = false;
    settings.sampleCountIni = 0.0;
    settings.variableSampleCount = true;
    settings.mieRayPhase = true;
    settings.tMaxMax = tMaxMax;
    settings.globalL = constants.sunIlluminance;
    settings.multiScatLutIndex = gSkyRayMarchingConstants.multiScatteringLutIndex;
    settings.rayMarchMinMaxSpp = constants.rayMarchMinMaxSpp;
    settings.multiScatteringLutRes = constants.multiScatteringLutRes;

    const SingleScatteringResult ss = IntegrateScatteredLuminance(worldPos, worldDir, constants.sunDirection, atmosphere, transmittanceLut, settings);

    L += ss.L;
    const float transmittance = Mean(ss.transmittance);
    return float4(L, 1.0 - transmittance);
}
