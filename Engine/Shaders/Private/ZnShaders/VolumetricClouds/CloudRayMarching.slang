// ボリューメトリック雲の描画パス(Nubis2/3 "Skies / Vertical Profile Model" 準拠)。
// フルスクリーン三角形で深度を読み、雲層(惑星シェル間)をレイマーチして
// float4(輝度, 1-透過率) を出力する。合成は premultiplied alpha(SkyAtmosphere と同じ規約)。
//
// 資料準拠の要素:
// - ステップ: step = near + farOffset × distance / adjustment(距離線形。反復数で区間を割らない)
// - ジッタ: 近くはアニメーション、遠くは静的(遠景の雲をシマーさせない)
// - ノイズ: 距離に応じて MIP を上げてサンプル
// - 空領域判定は dimensional profile のみ(ノイズ読みなしの安価版)
// - ライティング: LightEnergy = Direct + Ambient
//     Direct  = Transmittance × HG(g1) + ms_volume × HG(g2)
//     Ambient = pow(1 - dimensional_profile, 0.5) × ambientStrength
//   蓄積: intensity += energy × opacity × (1-absorb); absorb += opacity × (1-absorb)
//   (opacity は資料では density そのままだが、本実装は可変ステップ長のため
//    1-exp(-density×extinction×step) で正規化する=ステップ長に依存しない)
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Scene.PerView;
import ZnShaders.Shading.DeferredCommon; // EvaluateIrradianceSh(空色アンビエント)
import ZnShaders.SkyAtmosphere.Common;   // TransmittanceLutUvFromRadii(太陽方向の大気透過率)
import ZnShaders.VolumetricClouds.Common;

// パス定数(b2)。
struct CloudRayMarchingPassConstants
{
    VolumetricCloudsConstants clouds;
};
ConstantBuffer<CloudRayMarchingPassConstants> gCloudRayMarchingConstants : register(b2);

// Interleaved Gradient Noise(Jimenez 2014)。frameIndex で時間的にずらす。
float InterleavedGradientNoise(float2 pixel, uint frameIndex)
{
    pixel += float(frameIndex & 63u) * 5.588238;
    return frac(52.9829189 * frac(0.06711056 * pixel.x + 0.00583715 * pixel.y));
}

// 太陽方向の光学的深さ。5 サンプル・指数的にステップを広げる。
// 資料(Nubis 2017): 「ライト方向のコーンで 5 サンプル、サンプルごとに LOD を下げる。
// コーンサンプルと LOD 低下がアーティファクトを平滑化する」→ MIP をサンプルごとに上げ、
// サンプル点を太陽軸から横へ散らして距離に比例して広がるコーンにする(直線 5 点だと
// 単一ノイズ柱を貫通して自己影が縞状に硬くなる。コーンは周囲の密度を平均して半影が滑らかになる)。
static const float2 kSunConeOffsets[5] = {
    float2( 0.000,  0.000), float2( 0.707,  0.407), float2(-0.550,  0.700),
    float2(-0.450, -0.750), float2( 0.800, -0.520),
};
static const float kSunConeSpread = 0.35; // 進行距離に対するコーン半径比(tan の近似)

float SampleSunOpticalDepth(
    VolumetricCloudsConstants c,
    Texture3D<float4> noiseTex,
    Texture2D<float4> weatherMap,
    float3 posKm,
    float mipLevel)
{
    // 太陽軸に直交する基底(コーンの横ずらし用)。
    const float3 axisSeed = (abs(c.sunDirection.z) > 0.99) ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.0, 1.0);
    const float3 coneU = normalize(cross(c.sunDirection, axisSeed));
    const float3 coneV = cross(coneU, c.sunDirection);

    float opticalDepth = 0.0;
    float stepKm = 0.12;
    float t = stepKm * 0.5;
    [unroll]
    for (int i = 0; i < 5; ++i)
    {
        const float2 offset = kSunConeOffsets[i] * (t * kSunConeSpread);
        const float3 samplePos = posKm + c.sunDirection * t + coneU * offset.x + coneV * offset.y;
        CloudSample s = SampleCloudProfile(c, weatherMap, samplePos);
        if (s.dimensionalProfile > kDimensionalProfileThreshold)
        {
            // 近い 2 サンプルはノイズ込みのフル密度(MIP はサンプルごとに +0.6)、遠くはプロファイルのみ。
            const float density = (i < 2)
                ? SampleCloudDensity(c, noiseTex, s, samplePos, mipLevel + float(i) * 0.6)
                : s.dimensionalProfile;
            opticalDepth += density * c.extinction * stepKm;
        }
        t += stepKm;
        stepKm *= 2.0; // 0.12, 0.24, 0.48, 0.96, 1.92 km ≈ 3.7km レンジ
    }
    return opticalDepth;
}

// 太陽光の減衰(資料 Nubis 2017): 「2 本の Beer-Lambert を max で合成する。2 本目は減衰を弱めて
// 光を雲の奥へ押し込む(ただし影響は抑える)」。1 本だと光学的深さが即飽和して雲体が真っ黒
// =チョーク状の平坦な見た目になる。
float SunAttenuation(float opticalDepth)
{
    return max(exp(-opticalDepth), exp(-opticalDepth * 0.25) * 0.7);
}

// 雲層シェル [bottom, top] とのマーチ区間 [tStart, tEnd] を求める。区間が無ければ false。
bool GetCloudLayerRange(VolumetricCloudsConstants c, float3 origin, float3 dir, out float tStart, out float tEnd)
{
    const float shellBottom = c.bottomRadiusKm + c.cloudBottomKm;
    const float shellTop = c.bottomRadiusKm + c.cloudTopKm;
    const float height = length(origin);
    const float2 iBottom = RaySphere(origin, dir, shellBottom);
    const float2 iTop = RaySphere(origin, dir, shellTop);

    tStart = 0.0;
    tEnd = 0.0;
    if (height < shellBottom)
    {
        // 雲層の下(通常ケース)。地面に遮られるレイは雲なし。
        // 注意: この判定を RaySphere(origin, dir, bottomRadiusKm) で行ってはならない。
        // 惑星半径スケールでは判別式が |origin|^2 - R^2(4e7 同士の減算)を含み、fp32 の
        // 桁落ちノイズが判別式(水平線付近で ≈0)と同桁になり、hit/miss が画素ごとに反転して
        // 水平線帯に恒久的なドット格子(蓄積不能な明滅ノイズ)を作る。
        // 代わりに高度ベースの地平線角テストを使う: 高度 h の地平線方向余弦は
        // cosHorizon = -sqrt(h(2R+h)) / (R+h)。h(~数m)は小さく安定で、画素間で滑らか。
        const float altitude = max(height - c.bottomRadiusKm, 0.0);
        const float cosHorizon = -sqrt(altitude * (2.0 * c.bottomRadiusKm + altitude))
            / (c.bottomRadiusKm + altitude);
        const float upDot = dot(origin, dir) / max(height, 0.0001);
        if (upDot < cosHorizon)
        {
            return false;
        }
        tStart = iBottom.y;
        tEnd = iTop.y;
    }
    else if (height <= shellTop)
    {
        // 雲層の中。
        tStart = 0.0;
        tEnd = (iBottom.x > 0.0) ? iBottom.x : iTop.y;
    }
    else
    {
        // 雲層の上。上端シェルに当たらなければ雲なし。
        if (iTop.x < 0.0)
        {
            return false;
        }
        tStart = iTop.x;
        tEnd = (iBottom.x > 0.0) ? iBottom.x : iTop.y;
    }
    tEnd = min(tEnd, tStart + c.maxMarchKm);
    return tEnd > tStart;
}

[shader("vertex")]
FullscreenVsOut VsCloudRayMarching(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// MRT 出力: 散乱(premultiplied 輝度 + 吸収)と、時間再投影用の代表距離(km)。
struct CloudRayMarchOutput
{
    float4 scattering : SV_Target0; // float4(輝度, 1-透過率)
    float distanceKm : SV_Target1;  // 最初に密度に当たった距離(未ヒットは層開始距離)
};

[shader("pixel")]
CloudRayMarchOutput PsCloudRayMarching(FullscreenVsOut input)
{
    const VolumetricCloudsConstants c = gCloudRayMarchingConstants.clouds;

    const float2 pixPos = input.position.xy;
    const float2 uv = pixPos / c.screenResolution;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);

    // 視線方向(スカイ空間)。SkyRayMarching と同じく遠方点の逆射影から復元する。
    const float3 origin = c.cameraPosKm;
    const float3 dir = normalize(CloudUnprojectClip(c, float3(ndc, kCloudRayDirectionDepth)) - origin);

    CloudRayMarchOutput result;
    result.scattering = float4(0.0, 0.0, 0.0, 0.0); // premult: (0,0,0,0) はシーン素通し
    result.distanceKm = 0.0;

    // マーチ区間。雲層に当たらないレイは何も描かない。
    float tStart;
    float tEnd;
    if (!GetCloudLayerRange(c, origin, dir, tStart, tEnd))
    {
        return result;
    }
    result.distanceKm = tStart; // 未ヒット時の再投影用の既定距離 = 層の開始

    // ジオメトリに遮られる区間を刈る(reverse-Z: 0 = 遠平面 = ジオメトリ無し)。
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)c.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    const float depth = depthTex.Load(int3(int2(pixPos), 0)).x;
    if (depth > 0.0)
    {
        const float tGeometry = length(CloudUnprojectClip(c, float3(ndc, depth)) - origin);
        if (tGeometry <= tStart)
        {
            return result;
        }
        tEnd = min(tEnd, tGeometry);
    }

    DescriptorHandle<Texture3D<float4>> noiseHandle = (DescriptorHandle<Texture3D<float4>>)c.noiseIndex;
    DescriptorHandle<Texture2D<float4>> weatherHandle = (DescriptorHandle<Texture2D<float4>>)c.weatherMapIndex;
    Texture3D<float4> noiseTex = noiseHandle;
    Texture2D<float4> weatherMap = weatherHandle;

    // ---- デバッグ可視化: 密度パイプラインの各段階をレイ上の最大値の白黒で表示(不透明)。 ----
    if (c.debugMode != 0)
    {
        float debugValue = 0.0;
        const float debugStep = (tEnd - tStart) / 64.0;
        for (uint di = 0; di < 64; ++di)
        {
            const float3 posKm = origin + dir * (tStart + debugStep * (float(di) + 0.5));
            CloudSample s = SampleCloudProfile(c, weatherMap, posKm);
            if (c.debugMode == kCloudDebugDimensionalProfile)
            {
                debugValue = max(debugValue, s.dimensionalProfile);
            }
            else if (c.debugMode == kCloudDebugNoiseComposite)
            {
                // 合成値は空領域でも見たい(シルエットを作る場なので)。dp は仮に 0.5 で評価する。
                CloudSample flat = s;
                flat.dimensionalProfile = max(s.dimensionalProfile, 0.5);
                flat.type = 0.5;
                debugValue = max(debugValue, SampleNoiseComposite(c, noiseTex, flat, posKm, 0.0));
            }
            else if (s.dimensionalProfile > kDimensionalProfileThreshold)
            {
                // kCloudDebugDensity
                debugValue = max(debugValue, SampleCloudDensity(c, noiseTex, s, posKm, 0.0));
            }
        }
        result.scattering = float4(debugValue, debugValue, debugValue, 1.0); // 不透明表示(空を置き換える)
        result.distanceKm = tStart;
        return result;
    }

    // Nubis のステップ定数(km へ換算し、フル解像度向けに ~16 倍。時間蓄積が縞とノイズを均す)。
    const uint maxIterations = max(c.stepCount, 16u);
    const float kNearStepKm = 0.048;
    const float kFarStepOffsetKm = 0.96;
    const float kStepAdjustmentKm = 16.384;
    const float kMipPerKm = 0.25; // 距離 4km ごとに MIP +1

    // ジッタは常時アニメーション(時間蓄積前提。フレームごとに違う位相をサンプルし、
    // 蓄積がステップの等高線(同心円の縞)を消す=資料の temporal upscaling の役割)。
    const float jitter = InterleavedGradientNoise(pixPos, gViewParams.frameIndex);

    const float cosTheta = dot(dir, c.sunDirection);
    // 一次散乱は二葉 HG: 強い前方(銀縁)+ 弱い後方散乱。太陽を背にした雲が
    // 前方単葉だと不自然に暗く落ちる(実雲は後方散乱で僅かに明るく返す)。
    const float phasePrimary = lerp(
        HenyeyGreenstein(cosTheta, c.phasePrimaryG),
        HenyeyGreenstein(cosTheta, -0.15),
        0.3);
    const float phaseSecondary = HenyeyGreenstein(cosTheta, c.phaseSecondaryG);

    // 太陽方向の大気透過率(雲層への入射点で 1 回サンプル)。雲層厚(数 km)は大気スケール高より
    // 薄く、太陽天頂角も画面内でほぼ一定なので、レイごとの 1 サンプルで十分。掛けないと低い太陽で
    // 雲だけ大気圏外の白さのまま残り、減衰済みの空・地表と色が食い違う(夕焼けで雲が赤くならない)。
    float3 sunTransmittance = 1.0;
    if (c.transmittanceLutIndex != 0xFFFFFFFF)
    {
        const float3 entryKm = origin + dir * tStart;
        const float entryHeight = max(length(entryKm), c.bottomRadiusKm + 1.0e-3);
        const float sunZenithCos = dot(c.sunDirection, entryKm / max(length(entryKm), 1.0e-6));
        float2 transmittanceUv;
        TransmittanceLutUvFromRadii(c.bottomRadiusKm, c.topRadiusKm, entryHeight, sunZenithCos, transmittanceUv);
        Texture2D<float4> transmittanceLut = (DescriptorHandle<Texture2D<float4>>)c.transmittanceLutIndex;
        sunTransmittance = transmittanceLut.SampleLevel(gSkyLinearClampSampler, transmittanceUv, 0).rgb;
    }

    // 環境光の色 = 天頂の空の放射照度(SH)。雲は空の下にあるので上面が受けるのは空色
    // (晴天なら青み)であって太陽色ではない。SH 未キャプチャ時は従来の太陽色近似へ
    // (フォールバックも透過率で減光する。空の放射照度も日没では同様に落ちるため)。
    const float3 ambientLuminance = (c.skyIrradianceShIndex != 0xFFFFFFFF)
        ? EvaluateIrradianceSh(c.skyIrradianceShIndex, float3(0.0, 1.0, 0.0)) // SH はワールド(Y-up)
        : c.sunIlluminance * sunTransmittance * 0.16;

    // 蓄積(資料の積分。direct と ambient を別々に貯めて最後に色を掛ける)。
    float directIntensity = 0.0;
    float ambientIntensity = 0.0;
    float lightAbsorption = 0.0;
    float firstHitT = -1.0;
    float t = tStart;

    for (uint i = 0; i < maxIterations; ++i)
    {
        if (t >= tEnd)
        {
            break;
        }

        // 距離線形のステップ(資料の式)。
        const float stepKm = kNearStepKm + (kFarStepOffsetKm * t) / kStepAdjustmentKm;
        const float sampleT = min(t + stepKm * jitter, tEnd);
        const float3 posKm = origin + dir * sampleT;
        const float mipLevel = sampleT * kMipPerKm;

        // 空領域判定は dimensional profile のみ(資料: ノイズはここでは読まない)。
        CloudSample s = SampleCloudProfile(c, weatherMap, posKm);
        if (s.dimensionalProfile > kDimensionalProfileThreshold)
        {
            const float density = SampleCloudDensity(c, noiseTex, s, posKm, mipLevel);
            if (density > 0.0)
            {
                if (firstHitT < 0.0)
                {
                    firstHitT = sampleT; // 再投影用の代表距離
                }

                // ---- Direct Scattering = T × HG(g1) + ms_volume × HG(g2)(資料の式) ----
                // 減衰は 2 本の Beer-Lambert の max(2017 資料。1 本だと即飽和して雲体が平坦になる)。
                const float opticalDepth = SampleSunOpticalDepth(c, noiseTex, weatherMap, posKm, mipLevel);
                const float attenuatedLight = SunAttenuation(opticalDepth);

                float msVolume = Remap(s.dimensionalProfile * stepKm * 20.0, 0.1, 1.0, 0.0, 1.0)
                    * pow(max(s.coverage * s.type, 0.0001), 0.25);
                msVolume *= pow(max(attenuatedLight, 0.0001), c.msDepthPower);
                msVolume *= pow(max(s.heightFraction, 0.0001), c.msHeightPower);

                const float directScattering = attenuatedLight * phasePrimary + msVolume * phaseSecondary;

                // ---- Ambient Scattering = pow(1 - dimensional_profile, 0.5)(資料の式) ----
                // 薄い縁ほど空からの光を受ける=雲の立体感の源。空の見える割合(上面ほど大)を
                // 高さで強めに変調し、平らな雲底を暗く落とす(積雲の陰影の主成分)。
                const float skyVisibility = 0.15 + 0.85 * pow(s.heightFraction, 1.5);
                const float ambientScattering = pow(saturate(1.0 - s.dimensionalProfile), 0.5)
                    * skyVisibility * c.ambientStrength;

                // ---- 蓄積(資料の積分)。opacity はステップ長で正規化(可変ステップのため)。 ----
                const float stepOpacity = 1.0 - exp(-density * c.extinction * stepKm);
                const float weight = stepOpacity * (1.0 - lightAbsorption);
                directIntensity += directScattering * weight;
                ambientIntensity += ambientScattering * weight;
                lightAbsorption += weight;

                if (lightAbsorption > 0.995)
                {
                    lightAbsorption = 1.0;
                    break; // 完全不透明: 以降のサンプルは寄与しない
                }
            }
        }

        t += stepKm;
    }

    // color = direct × sun_color + ambient × ambient_color(資料)。環境光色は天頂の空放射照度(上で解決済み)。
    // 太陽色には大気透過率を畳む(夕焼けの赤/減光。空・地表のライティングと同じ扱い)。
    const float3 luminance = c.sunIlluminance * sunTransmittance * directIntensity + ambientLuminance * ambientIntensity;
    result.scattering = float4(luminance, lightAbsorption);
    result.distanceKm = firstHitT > 0.0 ? firstHitT : tStart;
    return result;
}
