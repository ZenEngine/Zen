// TAA resolve(compute)。HDR シーンカラー(雲合成後・トーンマップ前)へ履歴を蓄積する。
//  1. 3×3 の closest-depth dilation で velocity のフェッチ位置を決める(エッジのゴースト防止)
//  2. velocity≠0 はそれで、0 は depth+prevViewProj のカメラ再投影で prevUv を得る(静的シーン経路)
//  3. 履歴を Catmull-Rom 9-tap でサンプル(バイリニア蓄積のぼけ防止)
//  4. 3×3 近傍の YCoCg 分散クリップ(μ±γσ)で履歴を拘束(ゴースト除去)
//  5. 輝度重み付きブレンド(ハイライトのちらつき抑制)
// 出力 = HistoryTexture の cur(全画素上書き契約)。次段(AutoExposure/Tonemap)はこれを読む。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.View;   // ワールド座標復元 / 前フレーム再投影
import ZnShaders.Core.Color;  // LumaRec601(輝度重みブレンド)

struct TaaResolveConstants
{
    uint sceneColorIndex; // 現フレーム HDR(RGBA16F)の SRV
    uint historyIndex;    // 前フレーム履歴の SRV(historyValid=0 のとき未使用)
    uint velocityIndex;   // velocity(RG16F、UV 空間)の SRV
    uint depthIndex;      // シーン深度(reverse-Z)の SRV

    uint outputUavIndex;  // 出力(履歴 cur)の UAV
    uint historyValid;    // 0 = 履歴無効(初回/リサイズ)→ 現在値パススルー
    uint width;
    uint height;

    float blendFactor;    // 履歴の重み(既定 0.9)
    float clipGamma;      // 分散クリップの γ(既定 1.0)
    float pad0;
    float pad1;
};
ConstantBuffer<TaaResolveConstants> gTaa : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp。
SamplerState gTaaLinearClamp : register(s2);

float3 RgbToYCoCg(float3 c)
{
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
                  0.5 * c.r - 0.5 * c.b,
                  -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// 履歴色を μ±extents の AABB へ「中心方向へ引き戻す」(クリップ)。チャンネル独立の clamp は
// 箱の角へ張り付いて色相が回るため、色ベクトルの方向を保つこの形が標準(Salvi/Playdead)。
float3 ClipToAabb(float3 center, float3 extents, float3 color)
{
    const float3 delta = color - center;
    const float3 unit = delta / max(extents, 1e-6);
    const float maxUnit = max(abs(unit.x), max(abs(unit.y), abs(unit.z)));
    return maxUnit > 1.0 ? center + delta / maxUnit : color;
}

// Catmull-Rom 9-tap(バイリニア 9 フェッチに分解した 4×4 フィルタ)。履歴の累積ぼけを防ぐ。
float3 SampleHistoryCatmullRom(Texture2D<float4> history, float2 uv, float2 texelSize)
{
    const float2 samplePos = uv / texelSize;
    const float2 texPos1 = floor(samplePos - 0.5) + 0.5;
    const float2 f = samplePos - texPos1;

    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);

    const float2 w12 = w1 + w2;
    const float2 offset12 = w2 / w12;

    const float2 texPos0 = (texPos1 - 1.0) * texelSize;
    const float2 texPos3 = (texPos1 + 2.0) * texelSize;
    const float2 texPos12 = (texPos1 + offset12) * texelSize;

    float3 result = 0.0;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos0.x, texPos0.y), 0).rgb * w0.x * w0.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos12.x, texPos0.y), 0).rgb * w12.x * w0.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos3.x, texPos0.y), 0).rgb * w3.x * w0.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos0.x, texPos12.y), 0).rgb * w0.x * w12.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos12.x, texPos12.y), 0).rgb * w12.x * w12.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos3.x, texPos12.y), 0).rgb * w3.x * w12.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos0.x, texPos3.y), 0).rgb * w0.x * w3.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos12.x, texPos3.y), 0).rgb * w12.x * w3.y;
    result += history.SampleLevel(gTaaLinearClamp, float2(texPos3.x, texPos3.y), 0).rgb * w3.x * w3.y;
    return max(result, 0.0); // 負のローブは HDR で発色事故になるのでクランプ
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTaaResolve(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x >= gTaa.width || dispatchThreadId.y >= gTaa.height)
    {
        return;
    }
    const int2 pixel = int2(dispatchThreadId.xy);

    DescriptorHandle<Texture2D<float4>> sceneHandle = (DescriptorHandle<Texture2D<float4>>)gTaa.sceneColorIndex;
    Texture2D<float4> sceneTex = sceneHandle;
    DescriptorHandle<RWTexture2D<float4>> outHandle = (DescriptorHandle<RWTexture2D<float4>>)gTaa.outputUavIndex;
    RWTexture2D<float4> output = outHandle;

    const float4 current = sceneTex.Load(int3(pixel, 0));
    if (gTaa.historyValid == 0)
    {
        output[pixel] = current; // 履歴なし(初回/リサイズ/カット)はパススルー
        return;
    }

    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gTaa.depthIndex;
    Texture2D<float4> depthTex = depthHandle;
    DescriptorHandle<Texture2D<float2>> velocityHandle = (DescriptorHandle<Texture2D<float2>>)gTaa.velocityIndex;
    Texture2D<float2> velocityTex = velocityHandle;

    const float2 texelSize = float2(1.0 / gTaa.width, 1.0 / gTaa.height);
    const float2 uv = (float2(pixel) + 0.5) * texelSize;

    // ---- 1) closest-depth dilation: 3×3 で最も手前(reverse-Z=最大)のピクセルの velocity を使う。 ----
    float closestDepth = 0.0;
    int2 closestPixel = pixel;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 p = clamp(pixel + int2(dx, dy), int2(0, 0), int2(gTaa.width - 1, gTaa.height - 1));
            const float d = depthTex.Load(int3(p, 0)).x;
            if (d > closestDepth)
            {
                closestDepth = d;
                closestPixel = p;
            }
        }
    }

    // ---- 2) prevUv: velocity 優先、ゼロ(静的)はカメラ再投影。空(depth==0)は無限遠として方向だけ再投影。 ----
    float2 prevUv = uv;
    const float2 velocity = velocityTex.Load(int3(closestPixel, 0));
    if (any(velocity != 0.0))
    {
        prevUv = uv - velocity;
    }
    else
    {
        const float depth = depthTex.Load(int3(pixel, 0)).x;
        if (depth > 0.0)
        {
            // 復元・再投影とも unjittered 行列の組で行う(velocity 経路と同じ規約)。ジッタ入り
            // invViewProj と混ぜると、再投影誤差がジッタ位相で毎フレーム振動して静止画素がぼける。
            const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProjUnjittered, uv, depth);
            bool valid;
            const float2 reproj = UvFromWorldPosition(gViewParams.prevViewProj, worldPos, valid); // unjittered
            if (valid)
            {
                prevUv = reproj;
            }
        }
        else
        {
            // 空/雲(depth==0)は無限遠: 視線方向だけを前フレーム行列で再投影する(w=0 で平行移動が消える)。
            // 「同位置」のままだとカメラの回転で空の中身(雲・太陽・地平線・ジオメトリの縁の履歴)が
            // 画面に貼り付いて残像になる。雲は数 km 以上先なので無限遠扱いで十分。
            const float3 dirW = CameraRayDirection(gViewParams.invViewProjUnjittered, uv);
            const float4 prevClip = mul(gViewParams.prevViewProj, float4(dirW, 0.0));
            if (prevClip.w > 0.0)
            {
                prevUv = NdcToUv(prevClip.xy / prevClip.w);
            }
        }
    }
    if (any(prevUv < 0.0) || any(prevUv > 1.0))
    {
        output[pixel] = current; // 画面外からの再投影は蓄積しない
        return;
    }

    // ---- 3) 履歴サンプル(Catmull-Rom)。 ----
    DescriptorHandle<Texture2D<float4>> historyHandle = (DescriptorHandle<Texture2D<float4>>)gTaa.historyIndex;
    Texture2D<float4> historyTex = historyHandle;
    float3 history = SampleHistoryCatmullRom(historyTex, prevUv, texelSize);

    // ---- 4) YCoCg 分散クリップ(μ±γσ)で履歴を近傍分布へ拘束。 ----
    float3 m1 = 0.0;
    float3 m2 = 0.0;
    [unroll]
    for (int cy = -1; cy <= 1; ++cy)
    {
        [unroll]
        for (int cx = -1; cx <= 1; ++cx)
        {
            const int2 p = clamp(pixel + int2(cx, cy), int2(0, 0), int2(gTaa.width - 1, gTaa.height - 1));
            const float3 c = RgbToYCoCg(sceneTex.Load(int3(p, 0)).rgb);
            m1 += c;
            m2 += c * c;
        }
    }
    const float3 mu = m1 / 9.0;
    const float3 sigma = sqrt(max(m2 / 9.0 - mu * mu, 0.0));
    const float3 historyYcc = ClipToAabb(mu, gTaa.clipGamma * sigma, RgbToYCoCg(history));
    history = max(YCoCgToRgb(historyYcc), 0.0);

    // ---- 5) 輝度重み付きブレンド(HDR のハイライトフリッカ抑制)。 ----
    const float3 currentRgb = current.rgb;
    const float lumaC = LumaRec601(currentRgb);
    const float lumaH = LumaRec601(history);
    const float wH = gTaa.blendFactor / (1.0 + lumaH);
    const float wC = (1.0 - gTaa.blendFactor) / (1.0 + lumaC);
    const float3 resolved = (history * wH + currentRgb * wC) / max(wH + wC, 1e-6);

    output[pixel] = float4(resolved, current.a);
}
