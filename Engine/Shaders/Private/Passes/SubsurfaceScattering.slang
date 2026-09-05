// スクリーンスペース・サブサーフェス散乱(肌)。ライティングパスが分離した肌の拡散放射照度
// (アルベド乗算前)を Burley 正規化拡散プロファイルで円盤ぼかしし、アルベドを掛けてシーンカラーへ加算する。
//
// 方式(GoW/Horizon 系の特化): プロファイル 1 種固定・固定サンプル数・肌画素以外は分岐でスキップ・
// 半径はワールド距離を深度で画素へ射影。半径サンプルは Burley CDF の閉形式逆関数(重要度サンプリング)、
// 角度は黄金角 + IGN 回転(時間位相は TAA 有効時のみ。無効時は固定ディザ = ちらつかない)。重みは色別プロファイル比を Σ で正規化(境界=非肌/深度差の
// 棄却が色ずれにならない)。分離 2 パス(SSSS)ではなく 1 パス円盤 = 中間バッファ無し・肌画素だけの負荷。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.Math;
import ZnShaders.Shading.Subsurface;
import ZnShaders.Core.Sampling; // InterleavedGradientNoise(正典)

struct SubsurfaceScatteringConstants
{
    uint sceneColorIndex;   // ライティング出力(肌は鏡面のみ・非肌は完成値)SRV
    uint sssDiffuseIndex;   // 肌の拡散放射照度 SRV(非肌 = 0)
    uint baseColorIndex;    // G-Buffer0 SRV(rgb アルベド / a シェーディングモデル)
    uint rmIndex;           // G-Buffer2 SRV(roughness/metallic)

    uint depthIndex;        // シーン深度 SRV(reverse-Z)
    uint outputUavIndex;    // 合成後シーンカラー UAV(RGBA16F)
    uint width;
    uint height;

    uint sampleCount;       // 円盤サンプル数(中心を含む)
    float depthLinearizeMul; // viewZ = mul / (add - depth)(XeGTAO と同じ規約。無限遠 reverse-Z は mul=-near, add=0)
    float depthLinearizeAdd;
    float maxRadiusU;       // 半径サンプルの u 上限(CDF の裾を切る。0.97 ≈ 3.5d)

    float2 tanHalfFov;      // (x, y)。1 画素のワールド幅 = viewZ × 2 tanHalfFov / 解像度
    float depthRejectScale; // 深度差の棄却スケール(d0 の倍数。この距離で重み 0)
    uint noiseFrameIndex;   // IGN の時間位相。TAA 有効時のみ frameIndex%64、無効時は 0 固定(位相を回すとちらつく)

    float3 diffusionDistanceWs; // 色別拡散距離 d(Burley)。x を半径サンプリングの基準 d0 とする(最大であること)
    float _pad1;
};
ConstantBuffer<SubsurfaceScatteringConstants> gSss : register(b2);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

float LinearViewZ(float depth)
{
    return gSss.depthLinearizeMul / (gSss.depthLinearizeAdd - depth);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSubsurfaceScattering(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (pixel.x >= int(gSss.width) || pixel.y >= int(gSss.height))
    {
        return;
    }

    Texture2D<float4> sceneColorTex = (DescriptorHandle<Texture2D<float4>>)gSss.sceneColorIndex;
    Texture2D<float4> diffuseTex = (DescriptorHandle<Texture2D<float4>>)gSss.sssDiffuseIndex;
    Texture2D<float4> baseColorTex = (DescriptorHandle<Texture2D<float4>>)gSss.baseColorIndex;
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gSss.rmIndex;
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gSss.depthIndex;
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gSss.outputUavIndex;

    const float4 sceneColor = sceneColorTex.Load(int3(pixel, 0));
    const float4 baseColor = baseColorTex.Load(int3(pixel, 0));
    const float depth = depthTex.Load(int3(pixel, 0)).x;

    // 非肌/背景: 完成値をそのまま通す(拡散バッファは 0)。
    if (depth <= 0.0 || !IsSubsurfacePixel(baseColor.a))
    {
        output[pixel] = sceneColor;
        return;
    }

    const float metallic = rmTex.Load(int3(pixel, 0)).y;
    const float3 diffuseColor = baseColor.rgb * (1.0 - metallic);
    const float3 centerIrradiance = diffuseTex.Load(int3(pixel, 0)).rgb;

    // 半径のワールド→画素変換(透視。正射影ビューは C++ 側がパスを積まない)。
    const float viewZ = LinearViewZ(depth);
    const float2 worldPerPixel = viewZ * 2.0 * gSss.tanHalfFov / float2(gSss.width, gSss.height);
    const float3 d = gSss.diffusionDistanceWs;
    const float d0 = d.x;
    const float maxRadiusWs = SampleBurleyRadius(d0, gSss.maxRadiusU);
    const float maxRadiusPx = maxRadiusWs / min(worldPerPixel.x, worldPerPixel.y);

    // カーネルがサブピクセル = ぼかし不要(遠景の肌。中心値をそのまま加算)。
    if (maxRadiusPx < 0.5 || gSss.sampleCount <= 1)
    {
        output[pixel] = float4(sceneColor.rgb + diffuseColor * centerIrradiance, sceneColor.a);
        return;
    }

    // 円盤サンプリング: 半径 = Burley 逆 CDF(層化 u)、角度 = 黄金角 × i + IGN 回転。
    const float noise = InterleavedGradientNoise(float2(pixel), gSss.noiseFrameIndex);
    const float rotation = noise * TWO_PI;
    static const float kGoldenAngle = 2.39996322972865332; // π(3 − √5)
    const float depthRejectWs = max(gSss.depthRejectScale * d0, 1e-4);

    float3 sum = 0.0;
    float3 weightSum = 0.0;
    const uint n = gSss.sampleCount;
    for (uint i = 0; i < n; ++i)
    {
        // u を [0, maxRadiusU) に層化(中心近傍は i=0 が担当)。frac で TAA フレーム間に位相を回す。
        const float u = frac((float(i) + noise) / float(n)) * gSss.maxRadiusU;
        const float r = SampleBurleyRadius(d0, u);
        const float angle = rotation + float(i) * kGoldenAngle;
        const float2 offsetPx = r * float2(cos(angle), sin(angle)) / worldPerPixel;
        const int2 samplePixel = clamp(pixel + int2(round(offsetPx)), int2(0, 0), int2(gSss.width - 1, gSss.height - 1));

        // 非肌画素・深度差の大きい画素は重み 0(正規化で補償 = 縁が暗くならない/他物体へ漏れない)。
        const float sampleAlpha = baseColorTex.Load(int3(samplePixel, 0)).a;
        const float sampleDepth = depthTex.Load(int3(samplePixel, 0)).x;
        if (!IsSubsurfacePixel(sampleAlpha) || sampleDepth <= 0.0)
        {
            continue;
        }
        const float dz = abs(LinearViewZ(sampleDepth) - viewZ);
        const float depthWeight = saturate(1.0 - dz / depthRejectWs);
        if (depthWeight <= 0.0)
        {
            continue;
        }

        const float3 w = BurleySampleWeight(r, d, d0) * depthWeight;
        sum += w * diffuseTex.Load(int3(samplePixel, 0)).rgb;
        weightSum += w;
    }

    // 全サンプル棄却(孤立画素)は中心値へフォールバック。
    const float3 blurred = select(weightSum > 1e-5, sum / max(weightSum, 1e-5), centerIrradiance);
    output[pixel] = float4(sceneColor.rgb + diffuseColor * blurred, sceneColor.a);
}
