// スクリーンスペース・サブサーフェス散乱(肌)。ライティングパスが分離した肌の拡散放射照度
// (アルベド乗算前)をぼかし、アルベドを掛けてシーンカラーへ**加算**する(全画面 PS・加算ブレンド。
// 非肌は discard = シーンカラーのコピーも出力 UAV も無い。Docs/Design/SubsurfaceScattering.md §8.2)。
//
// ぼかしの方式は 2 つ(§8.8 / §8.9):
//  - 円盤(PsSubsurfaceDisk): Burley 正規化拡散プロファイルを 2 次元の円盤で重要度サンプリングする。形はプロファイルどおり。
//    乱数を使う(角度 = 黄金角 + IGN 回転)ので、時間方向の蓄積で収束させる前提。
//  - 分離型(PsSubsurfaceSeparableH → PsSubsurfaceSeparableV): 横 1 回・縦 1 回の 1 次元のぼかし。核は CPU が
//    プロファイルごとに事前積分した周辺分布(Jimenez et al. 2015 "Separable Subsurface Scattering")。乱数を使わない。
//
// どちらも: 半径はワールド距離を深度で画素へ射影。プロファイルは**中心画素の枠**(G-Buffer2 の b)で決め、
// Subsurface Scale(a)を半径に掛ける。非肌・別の枠・深度差の大きいサンプルは棄却して有効な重みで正規化する
// (境界の色 B は棄却した重みの一部を中心値へ戻す — §8.6)。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.Math;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Shading.Subsurface;
import ZnShaders.Core.Sampling; // InterleavedGradientNoise(正典)

struct SubsurfaceScatteringConstants
{
    uint sssDiffuseIndex;   // ぼかす入力の SRV(円盤・横 = 肌の拡散放射照度 / 縦 = 横パスの結果)
    uint baseColorIndex;    // G-Buffer0 SRV(rgb アルベド / a シェーディングモデル)
    uint rmIndex;           // G-Buffer2 SRV(roughness / metallic / プロファイルの枠番号 / 1 − Scale)
    uint depthIndex;        // シーン深度 SRV(reverse-Z)

    uint width;
    uint height;
    uint sampleCount;       // 円盤サンプル数の上限(中心を含む)
    float samplesPerPixel;  // 適応サンプル: n = clamp(ceil(半径[px] × これ), 4, sampleCount)。0 = 常に上限

    float depthLinearizeMul; // viewZ = mul / (add - depth)(XeGTAO と同じ規約。無限遠 reverse-Z は mul=-near, add=0)
    float depthLinearizeAdd;
    float maxRadiusU;       // 半径サンプルの u 上限(CDF の裾を切る。0.97 ≈ 3.5d)
    float depthRejectScale; // 深度差の棄却スケール(d0 の倍数。この距離で重み 0)

    float2 tanHalfFov;      // (x, y)。1 画素のワールド幅 = viewZ × 2 tanHalfFov / 解像度
    uint noiseFrameIndex;   // IGN の時間位相。時間方向の蓄積が走るフレームだけ frameIndex%64、それ以外は 0 固定
    // プロファイルの表の SRV(Subsurface.slang の SubsurfaceProfileGpu × 256。無効 = 表なし = 下の既定の d)。
    uint profileBufferIndex;

    float3 diffusionDistanceWs; // 既定のプロファイルの色別拡散距離 d(Burley)。表が無いときに使う
    // 分離型の核の SRV(SubsurfaceKernelTap。枠ごとに kSubsurfaceKernelStride 要素。円盤では使わない)。
    uint kernelBufferIndex;

    uint kernelBase;        // 枠の中での核の先頭(核の組 = タップ数ごと)
    uint kernelTaps;        // 片側のタップ数 n(要素は 中心 + n 個)
    float followSurface;    // 分離型: 深度差のあるサンプルの値を中心値へ寄せる強さ(0 = 寄せない)
    float _pad0;
};
ConstantBuffer<SubsurfaceScatteringConstants> gSss : register(b2);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

float LinearViewZ(float depth)
{
    return gSss.depthLinearizeMul / (gSss.depthLinearizeAdd - depth);
}

// 中心画素から決まる値(肌でなければ valid = false)。
struct SkinCenter
{
    bool valid;
    bool hasTable;
    uint slot;             // プロファイルの枠番号
    float scale;           // Subsurface Scale
    float3 albedo;         // ぼかしの後に掛けるアルベド(PrePost では √アルベド)
    float3 d;              // 拡散距離(Scale 込み)
    float d0;              // 半径の基準 = 最大のチャネル
    float3 boundaryBleed;  // 境界の色 B
    float viewZ;
    float2 worldPerPixel;  // 1 画素のワールド幅(x, y)
};

SkinCenter LoadSkinCenter(int2 pixel)
{
    Texture2D<float4> baseColorTex = (DescriptorHandle<Texture2D<float4>>)gSss.baseColorIndex;
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gSss.rmIndex;
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gSss.depthIndex;

    SkinCenter c;
    c.valid = false;
    c.hasTable = gSss.profileBufferIndex != kInvalidResourceIndex;
    c.slot = 0;
    c.scale = 1.0;
    c.albedo = float3(0.0, 0.0, 0.0);
    c.d = gSss.diffusionDistanceWs;
    c.d0 = 1.0;
    c.boundaryBleed = float3(0.0, 0.0, 0.0);
    c.viewZ = 1.0;
    c.worldPerPixel = float2(1.0, 1.0);

    const float4 baseColor = baseColorTex.Load(int3(pixel, 0));
    const float depth = depthTex.Load(int3(pixel, 0)).x;
    if (depth <= 0.0 || !IsSubsurfacePixel(baseColor.a))
    {
        return c;
    }
    c.valid = true;

    const float4 rm = rmTex.Load(int3(pixel, 0));
    c.albedo = baseColor.rgb * (1.0 - rm.y);
    c.slot = DecodeSubsurfaceProfileSlot(rm.z);
    c.scale = DecodeSubsurfaceScale(rm.w);
    // この画素のプロファイル(G-Buffer2 の b = 枠番号 / a = 1 − Subsurface Scale。§8.1 / §8.4)。
    // Scale はぼかしの半径に掛かる: 0 で半径 0 = 「サブピクセル」の経路で中心値をそのまま足す = 既定モデルと同じ拡散。
    float3 profileD = gSss.diffusionDistanceWs;
    if (c.hasTable)
    {
        const SubsurfaceProfileGpu profile = LoadSubsurfaceProfile(gSss.profileBufferIndex, c.slot);
        profileD = profile.diffusionDistance;
        c.boundaryBleed = saturate(profile.boundaryBleed);
        // PrePost: 分離バッファは √アルベド込み(ライティングが掛けた)。ここでもう一度 √アルベドを掛ける。
        if (profile.albedoMode == kSubsurfaceAlbedoModePrePost)
        {
            c.albedo = sqrt(max(c.albedo, 0.0));
        }
    }
    c.d = max(profileD * c.scale, float3(1e-7, 1e-7, 1e-7));
    // 半径サンプリングの基準 = 最大のチャネル(プロファイル資産は赤が最大とは限らない)。
    c.d0 = max(c.d.x, max(c.d.y, c.d.z));

    // 半径のワールド→画素変換(透視。正射影ビューは C++ 側がパスを積まない)。
    c.viewZ = LinearViewZ(depth);
    c.worldPerPixel = c.viewZ * 2.0 * gSss.tanHalfFov / float2(gSss.width, gSss.height);
    return c;
}

// サンプル画素の重み(0..1)。非肌・背景・**別のプロファイルの画素**は 0(別のプロファイルは拡散距離もアルベドの掛け方も
// 違うので混ぜない)。深度差は depthRejectWs で 0 へ落ちる。outDepthDelta = 中心との視点距離の差。
float SampleValidity(SkinCenter c, int2 samplePixel, float depthRejectWs, out float outDepthDelta)
{
    Texture2D<float4> baseColorTex = (DescriptorHandle<Texture2D<float4>>)gSss.baseColorIndex;
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gSss.rmIndex;
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gSss.depthIndex;
    outDepthDelta = 0.0;
    const float sampleAlpha = baseColorTex.Load(int3(samplePixel, 0)).a;
    const float sampleDepth = depthTex.Load(int3(samplePixel, 0)).x;
    if (!IsSubsurfacePixel(sampleAlpha) || sampleDepth <= 0.0)
    {
        return 0.0;
    }
    if (c.hasTable && DecodeSubsurfaceProfileSlot(rmTex.Load(int3(samplePixel, 0)).z) != c.slot)
    {
        return 0.0;
    }
    outDepthDelta = abs(LinearViewZ(sampleDepth) - c.viewZ);
    return saturate(1.0 - outDepthDelta / depthRejectWs);
}

// 境界の色 B(プロファイル): 棄却した重み W_rej のうち B の割合だけを中心値へ戻す
//   結果 = (Σ w·E + B·W_rej·E_中心) / (Σ w + B·W_rej)。B = 0 は有効な重みだけで正規化。
// 全サンプル棄却(孤立画素)は中心値へフォールバック。
float3 NormalizeWithBoundaryBleed(SkinCenter c, float3 sum, float3 weightSum, float3 rejectedSum, float3 centerIrradiance)
{
    const float3 bleedWeight = c.boundaryBleed * rejectedSum;
    const float3 denominator = weightSum + bleedWeight;
    return select(denominator > 1e-5, (sum + bleedWeight * centerIrradiance) / max(denominator, 1e-5), centerIrradiance);
}

// ---- 円盤(Burley)----
// 戻り値 = ぼかした拡散放射照度(アルベド乗算前)。
float3 BlurDisk(SkinCenter c, int2 pixel)
{
    Texture2D<float4> diffuseTex = (DescriptorHandle<Texture2D<float4>>)gSss.sssDiffuseIndex;
    const float3 centerIrradiance = diffuseTex.Load(int3(pixel, 0)).rgb;

    const float maxRadiusWs = SampleBurleyRadius(c.d0, gSss.maxRadiusU);
    const float maxRadiusPx = maxRadiusWs / min(c.worldPerPixel.x, c.worldPerPixel.y);
    // カーネルがサブピクセル = ぼかし不要(遠景の肌・Scale 0。中心値をそのまま足す)。
    if (maxRadiusPx < 0.5 || gSss.sampleCount <= 1)
    {
        return centerIrradiance;
    }
    // サンプル数を半径に合わせる(§8.2): 小さい半径に上限ぶんのサンプルを使わない。
    uint n = gSss.sampleCount;
    if (gSss.samplesPerPixel > 0.0)
    {
        n = clamp(uint(ceil(maxRadiusPx * gSss.samplesPerPixel)), min(4u, gSss.sampleCount), gSss.sampleCount);
    }

    // 円盤サンプリング: 半径 = Burley 逆 CDF(層化 u)、角度 = 黄金角 × i + IGN 回転。
    const float noise = InterleavedGradientNoise(float2(pixel), gSss.noiseFrameIndex);
    const float rotation = noise * TWO_PI;
    static const float kGoldenAngle = 2.39996322972865332; // π(3 − √5)
    const float depthRejectWs = max(gSss.depthRejectScale * c.d0, 1e-4);
    const bool hasBleed = any(c.boundaryBleed > 0.0);

    float3 sum = 0.0;
    float3 weightSum = 0.0;
    float3 rejectedSum = 0.0; // 棄却した重みの合計(境界の色が 0 でないときだけ集める)
    for (uint i = 0; i < n; ++i)
    {
        // u を [0, maxRadiusU) に層化(中心近傍は i=0 が担当)。frac で蓄積フレーム間に位相を回す。
        const float u = frac((float(i) + noise) / float(n)) * gSss.maxRadiusU;
        const float r = SampleBurleyRadius(c.d0, u);
        const float angle = rotation + float(i) * kGoldenAngle;
        const float2 offsetPx = r * float2(cos(angle), sin(angle)) / c.worldPerPixel;
        const int2 samplePixel = clamp(pixel + int2(round(offsetPx)), int2(0, 0), int2(gSss.width - 1, gSss.height - 1));

        float depthDelta;
        const float validity = SampleValidity(c, samplePixel, depthRejectWs, depthDelta);
        if (validity <= 0.0 && !hasBleed)
        {
            continue;
        }
        const float3 wFull = BurleySampleWeight(r, c.d, c.d0);
        rejectedSum += wFull * (1.0 - validity);
        if (validity <= 0.0)
        {
            continue;
        }
        const float3 w = wFull * validity;
        sum += w * diffuseTex.Load(int3(samplePixel, 0)).rgb;
        weightSum += w;
    }
    return NormalizeWithBoundaryBleed(c, sum, weightSum, rejectedSum, centerIrradiance);
}

// ---- 分離型 ----
// 核の 1 タップ(C++ の SubsurfaceKernelTapGpu と同じ並び。16B)。
struct SubsurfaceKernelTap
{
    float offsetWs;   // 中心からの距離(ワールド・片側。Scale 1 のとき)
    float3 weight;    // 色チャネルごとの重み(中心 + 2 × 片側の和 = 1)
};
static const uint kSubsurfaceKernelTapStride = 16;
static const uint kSubsurfaceKernelStride = 15; // 枠ごとの要素数(片側 5 の組 = 6 要素 + 片側 8 の組 = 9 要素)

SubsurfaceKernelTap LoadKernelTap(uint slot, uint tap)
{
    ByteAddressBuffer kernels = (DescriptorHandle<ByteAddressBuffer>)gSss.kernelBufferIndex;
    return kernels.Load<SubsurfaceKernelTap>((slot * kSubsurfaceKernelStride + gSss.kernelBase + tap) * kSubsurfaceKernelTapStride);
}

// axis = (1, 0) 横 / (0, 1) 縦。戻り値 = その軸でぼかした値(アルベド乗算前)。
float3 BlurSeparable(SkinCenter c, int2 pixel, int2 axis)
{
    Texture2D<float4> inputTex = (DescriptorHandle<Texture2D<float4>>)gSss.sssDiffuseIndex;
    const float3 centerIrradiance = inputTex.Load(int3(pixel, 0)).rgb;

    const uint n = gSss.kernelTaps;
    const float worldPerPixel = axis.x != 0 ? c.worldPerPixel.x : c.worldPerPixel.y;
    // 核の位置は Scale 1 のワールド距離。Scale は位置に掛かる(プロファイルが一様に縮むので重みは変わらない)。
    const float pixelsPerWorld = c.scale / worldPerPixel;
    const float maxRadiusPx = LoadKernelTap(c.slot, n).offsetWs * pixelsPerWorld;
    if (maxRadiusPx < 0.5 || n == 0)
    {
        return centerIrradiance;
    }
    const float depthRejectWs = max(gSss.depthRejectScale * c.d0, 1e-4);
    const int2 maxPixel = int2(gSss.width - 1, gSss.height - 1);

    const float3 centerWeight = LoadKernelTap(c.slot, 0).weight;
    float3 sum = centerWeight * centerIrradiance;
    float3 weightSum = centerWeight;
    float3 rejectedSum = 0.0;
    for (uint i = 1; i <= n; ++i)
    {
        const SubsurfaceKernelTap tap = LoadKernelTap(c.slot, i);
        const int offsetPx = int(round(tap.offsetWs * pixelsPerWorld));
        for (int side = -1; side <= 1; side += 2)
        {
            const int2 samplePixel = clamp(pixel + axis * (offsetPx * side), int2(0, 0), maxPixel);
            float depthDelta;
            const float validity = SampleValidity(c, samplePixel, depthRejectWs, depthDelta);
            rejectedSum += tap.weight * (1.0 - validity);
            if (validity <= 0.0)
            {
                continue;
            }
            // 表面に沿わせる補正: 深度が中心と違うサンプルほど、値を中心値へ寄せる(斜めに見た面で、画面上は近いが
            // 表面上は遠い画素から光がにじみ過ぎるのを抑える)。
            const float follow = saturate(gSss.followSurface * depthDelta / depthRejectWs);
            const float3 value = lerp(inputTex.Load(int3(samplePixel, 0)).rgb, centerIrradiance, follow);
            const float3 w = tap.weight * validity;
            sum += w * value;
            weightSum += w;
        }
    }
    return NormalizeWithBoundaryBleed(c, sum, weightSum, rejectedSum, centerIrradiance);
}

[shader("vertex")]
FullscreenVsOut VsSubsurfaceScattering(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// 円盤: ぼかした拡散 × アルベドをシーンカラーへ加算する(加算ブレンド。非肌は discard)。
[shader("pixel")]
float4 PsSubsurfaceDisk(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    const SkinCenter c = LoadSkinCenter(pixel);
    if (!c.valid)
    {
        discard;
    }
    return float4(c.albedo * BlurDisk(c, pixel), 0.0);
}

// 分離型の横: 中間バッファ(RGBA16F。0 でクリア済み)へ書く。非肌は discard(0 のまま)。
[shader("pixel")]
float4 PsSubsurfaceSeparableH(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    const SkinCenter c = LoadSkinCenter(pixel);
    if (!c.valid)
    {
        discard;
    }
    return float4(BlurSeparable(c, pixel, int2(1, 0)), 0.0);
}

// 分離型の縦: 横の結果を縦にぼかし、アルベドを掛けてシーンカラーへ加算する。
[shader("pixel")]
float4 PsSubsurfaceSeparableV(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    const SkinCenter c = LoadSkinCenter(pixel);
    if (!c.valid)
    {
        discard;
    }
    return float4(c.albedo * BlurSeparable(c, pixel, int2(0, 1)), 0.0);
}
