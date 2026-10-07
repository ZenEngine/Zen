// 雲テクスチャのベイク / NDF 生成(Nubis Evolved 2022 + Nubis³ 2023 準拠)。
//   CsCloudBaseNoise  : 128^3 RGBA8(2023 p94): R=LF Curly-Alligator, G=HF Curly-Alligator, B=LF Alligator, A=HF Alligator。MIP 付き。起動時 1 回
//   CsCloudVpLut      : 128^2 RG(2022 p22/p26/p28): R=TopType LUT(x=type, y=height), G=BottomType LUT。起動時 1 回
//   CsCloudCirrusTex  : 512^2 RGB(2022 p65): R=cr_streaky, G=cr_wispy, B=cr_round。起動時 1 回
//   CsCloudNdfGenerate: 512^2 ×2(2022 p69-76 "NDF Generator"+Influence NDF): 毎フレーム(パラメータで進化)
import ZnShaders.Core.Math;     // Remap(正典)
import ZnShaders.Core.Sampling; // PcgHash(正典)

struct CloudNoiseGenPassConstants
{
    uint baseUavIndex;
    uint vpLutUavIndex;
    uint cirrusUavIndex;
    uint ndfAUavIndex;

    uint ndfBUavIndex;
    uint baseResolution;
    uint lutResolution;
    uint cirrusResolution;

    uint ndfResolution;
    uint outputMip;
    float evolutionTime;      // NDF 生成器の進化時間(秒 × 速度)
    float coverageBias;       // 天候状態

    float typeBias;
    float bottomTypeBias;
    float minHeight01;        // 雲底(NDF 範囲 0..1)
    float maxHeight01;        // 雲頂

    float heightVariation;    // 塊ごとの高さ変化量(0..1)
    float cirrusCoverage;
    float cirrusType;
    float coverageScale;

    uint influenceAIndex;     // Influence NDF(外部 SRV。0xFFFFFFFF = 無し)
    uint influenceBIndex;
    float influenceStrength;
    uint noiseSet;            // 0 = 2022(Perlin-Worley + Worley×3) 1 = 2023(Curly-Alligator / Alligator)

    // CsCloudNdfDownsample: 上位 mip(SRV は当該 mip のみの範囲)→ 下位 mip(UAV)。2x2 箱フィルタ。
    uint ndfSrcAIndex;
    uint ndfSrcBIndex;
    uint ndfDstResolution;    // 書き先 mip の一辺
    uint pad0;
};
ConstantBuffer<CloudNoiseGenPassConstants> gCloudNoiseGenConstants : register(b2);

SamplerState gNoiseGenLinearWrapSampler : register(s3);

// ===== ハッシュ(PCG = Core.Sampling の PcgHash) =====

float Hash1(uint3 p, uint seed)
{
    return float(PcgHash(p.x ^ PcgHash(p.y ^ PcgHash(p.z ^ seed)))) * (1.0 / 4294967295.0);
}

float3 Hash3(uint3 p, uint seed)
{
    return float3(Hash1(p, seed), Hash1(p, seed ^ 0x9E3779B9u), Hash1(p, seed ^ 0x85EBCA6Bu));
}

uint3 WrapCell(int3 cell, int period)
{
    return uint3((cell % period + period) % period);
}

// ===== タイル可能 Perlin =====

float3 GradientDir(uint3 cell, uint seed)
{
    const float3 v = Hash3(cell, seed) * 2.0 - 1.0;
    return normalize(v + float3(0.0001, 0.0002, 0.0003));
}

float TilingPerlin(float3 uvw, int frequency, uint seed)
{
    const float3 p = uvw * float(frequency);
    const int3 cell = int3(floor(p));
    const float3 f = p - floor(p);
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float corner[8];
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const int3 offset = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        corner[i] = dot(GradientDir(WrapCell(cell + offset, frequency), seed), f - float3(offset));
    }
    const float x0 = lerp(lerp(corner[0], corner[1], u.x), lerp(corner[2], corner[3], u.x), u.y);
    const float x1 = lerp(lerp(corner[4], corner[5], u.x), lerp(corner[6], corner[7], u.x), u.y);
    return lerp(x0, x1, u.z);
}

float TilingPerlinFbm(float3 uvw, int frequency, int octaves, uint seed)
{
    float sum = 0.0;
    float amplitude = 1.0;
    float total = 0.0;
    int freq = frequency;
    for (int i = 0; i < octaves; ++i)
    {
        sum += TilingPerlin(uvw, freq, seed ^ (0x1B873593u * uint(i + 1))) * amplitude;
        total += amplitude;
        amplitude *= 0.5;
        freq *= 2;
    }
    return saturate(sum / total * 1.8 * 0.5 + 0.5);
}

// ===== タイル可能 Worley(反転 F1) =====

float TilingWorley(float3 uvw, int frequency, uint seed)
{
    const float3 p = uvw * float(frequency);
    const int3 cell = int3(floor(p));
    const float3 f = p - floor(p);
    float minDistSq = 1e9;
    [unroll]
    for (int dz = -1; dz <= 1; ++dz)
    {
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int3 offset = int3(dx, dy, dz);
                const float3 diff = float3(offset) + Hash3(WrapCell(cell + offset, frequency), seed) - f;
                minDistSq = min(minDistSq, dot(diff, diff));
            }
        }
    }
    return 1.0 - saturate(sqrt(minDistSq));
}

float TilingWorleyFbm(float3 uvw, int frequency, uint seed)
{
    return TilingWorley(uvw, frequency, seed) * 0.625
         + TilingWorley(uvw, frequency * 2, seed ^ 0x68BC21EBu) * 0.25
         + TilingWorley(uvw, frequency * 4, seed ^ 0x02E5BE93u) * 0.125;
}

// ===== タイル可能 Alligator(2023 p93: Houdini の Alligator 系スパース畳み込みノイズ) =====
// セルごとのランダム点に半径/振幅付きの球カーネルを置き、「最大 − 二番目」で層状の畝を作る
// (Houdini の alligator と同じ骨格。定数は資料に無いので雲らしい lacunarity になるよう選定)。

float TilingAlligator(float3 uvw, int frequency, uint seed)
{
    const float3 p = uvw * float(frequency);
    const int3 cell = int3(floor(p));
    const float3 f = p - floor(p);
    float first = 0.0;
    float second = 0.0;
    [unroll]
    for (int dz = -1; dz <= 1; ++dz)
    {
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int3 offset = int3(dx, dy, dz);
                const uint3 wc = WrapCell(cell + offset, frequency);
                const float3 center = float3(offset) + Hash3(wc, seed);
                const float radius = lerp(0.6, 1.0, Hash1(wc, seed ^ 0x51A7E123u)); // ±1 セル走査なので半径 ≤ 1(超えると境界で不連続)
                const float amplitude = lerp(0.6, 1.0, Hash1(wc, seed ^ 0x2C9F1B77u));
                const float d = length(center - f) / radius;
                const float k = amplitude * saturate(1.0 - d * d) * saturate(1.0 - d * d);
                if (k > first)
                {
                    second = first;
                    first = k;
                }
                else if (k > second)
                {
                    second = k;
                }
            }
        }
    }
    return saturate((first - second) * 1.6);
}

float TilingAlligatorFbm(float3 uvw, int frequency, uint seed)
{
    return TilingAlligator(uvw, frequency, seed) * 0.625
         + TilingAlligator(uvw, frequency * 2, seed ^ 0x68BC21EBu) * 0.25
         + TilingAlligator(uvw, frequency * 4, seed ^ 0x02E5BE93u) * 0.125;
}

// 周期的な 3D curl(3 本の Perlin fbm をベクトルポテンシャルとし、中心差分で回転を取る)。
float3 TilingCurl3D(float3 uvw, int frequency, uint seed)
{
    const float e = 0.004;
    const float3 dx = float3(e, 0.0, 0.0);
    const float3 dy = float3(0.0, e, 0.0);
    const float3 dz = float3(0.0, 0.0, e);
    const uint s1 = seed;
    const uint s2 = seed ^ 0x7F4A7C15u;
    const uint s3 = seed ^ 0x3D4D51CBu;
    const float p3y = TilingPerlinFbm(uvw + dy, frequency, 2, s3) - TilingPerlinFbm(uvw - dy, frequency, 2, s3);
    const float p2z = TilingPerlinFbm(uvw + dz, frequency, 2, s2) - TilingPerlinFbm(uvw - dz, frequency, 2, s2);
    const float p1z = TilingPerlinFbm(uvw + dz, frequency, 2, s1) - TilingPerlinFbm(uvw - dz, frequency, 2, s1);
    const float p3x = TilingPerlinFbm(uvw + dx, frequency, 2, s3) - TilingPerlinFbm(uvw - dx, frequency, 2, s3);
    const float p2x = TilingPerlinFbm(uvw + dx, frequency, 2, s2) - TilingPerlinFbm(uvw - dx, frequency, 2, s2);
    const float p1y = TilingPerlinFbm(uvw + dy, frequency, 2, s1) - TilingPerlinFbm(uvw - dy, frequency, 2, s1);
    return float3(p3y - p2z, p1z - p3x, p2x - p1y) / (2.0 * e);
}

// Curly-Alligator(2023 p93): 反転 Alligator(網目)を curl で歪ませた wispy。
float TilingCurlyAlligator(float3 uvw, int frequency, uint seed)
{
    const float3 curl = TilingCurl3D(uvw, 2, seed ^ 0xC0A1F00Du);
    const float3 distorted = uvw + curl * 0.02;
    return 1.0 - TilingAlligatorFbm(distorted, frequency, seed);
}

float4 EvalBaseNoise(float3 uvw)
{
    if (gCloudNoiseGenConstants.noiseSet == 0u)
    {
        // 2022 p33: ch1 = Perlin-Worley、ch2-4 = 周波数を上げた反転 Worley。
        // wispy = lerp(r, g, dp) / billowy = lerp(b, a, ...) の枠に合わせ、R/G = Perlin-Worley 低/高、B/A = Worley 低/高。
        const float perlinLo = TilingPerlinFbm(uvw, 3, 5, 0xC0FFEEu);
        const float perlinHi = TilingPerlinFbm(uvw, 7, 4, 0xBEEFCAFEu);
        const float worleyLo = TilingWorleyFbm(uvw, 3, 0xDEADBEEFu);
        const float worleyHi = TilingWorleyFbm(uvw, 7, 0x0BAD5EEDu);
        // Perlin-Worley: Perlin を Worley で持ち上げる(Hillaire の生成器と同形)。
        // Hillaire の TileableVolumeNoise/main.cpp の有効行に合わせた式であり、Nubis 2017 p34 掲載の
        // remap(perlin, 1.0 - worley, 1.0, 0.0, 1.0) とは一致しない。
        const float pwLo = Remap(perlinLo, 0.0, 1.0, worleyLo, 1.0);
        const float pwHi = Remap(perlinHi, 0.0, 1.0, worleyHi, 1.0);
        return float4(pwLo, pwHi, worleyLo, worleyHi);
    }
    const float lfCurly = TilingCurlyAlligator(uvw, 3, 0xC0FFEE01u);
    const float hfCurly = TilingCurlyAlligator(uvw, 7, 0xC0FFEE02u);
    const float lfAlligator = TilingAlligatorFbm(uvw, 3, 0xA11164ABu);
    const float hfAlligator = TilingAlligatorFbm(uvw, 7, 0xA11164ACu);
    return float4(lfCurly, hfCurly, lfAlligator, hfAlligator);
}

uint MipSampleSpread(uint mip)
{
    return min(1u << mip, 16u); // 各 MIP は連続ノイズ場の箱フィルタ平均(粗い MIP ほどサンプル数を増やして真のローパスに近づける。一度きりのベイク)
}

// zen-shader-optimization: O1 一度きりのノイズ焼き込み。O3 だと PSO 生成(ドライバのコンパイル)が 20ms→4.0s(RTX 3070、2026-10-06)で GPU 時間は変わらない。descriptor index は定数バッファの固定位置 = 一様(O1 の nonuniform 落ちの対象外)
[numthreads(8, 8, 8)]
[shader("compute")]
void CsCloudBaseNoise(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint mip = gCloudNoiseGenConstants.outputMip;
    const uint res = gCloudNoiseGenConstants.baseResolution >> mip;
    if (any(dispatchThreadId >= uint3(res, res, res)))
    {
        return;
    }
    const uint spread = MipSampleSpread(mip);
    const float invRes = 1.0 / float(res);
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (uint sz = 0; sz < spread; ++sz)
    {
        for (uint sy = 0; sy < spread; ++sy)
        {
            for (uint sx = 0; sx < spread; ++sx)
            {
                const float3 sub = (float3(uint3(sx, sy, sz)) + 0.5) / float(spread);
                sum += EvalBaseNoise((float3(dispatchThreadId) + sub) * invRes);
            }
        }
    }
    RWTexture3D<float4> output = (DescriptorHandle<RWTexture3D<float4>>)gCloudNoiseGenConstants.baseUavIndex;
    output[dispatchThreadId] = sum / float(spread * spread * spread);
}

// ===== Vertical Profile LUT(2022 p21-28) =====
// TopType LUT: 3 つの高さ勾配(stratus / stratocumulus / cumulus)を type で加減速つきでブレンド。
// BottomType LUT: 0 = 底が濃い(すぐ 1 へ)、1 = 底が千切れる(広い垂直フォールオフ)。
// 勾配の in/out 点は資料に画像しか無いため、図の相対比から決めた値。

float HeightBand(float h, float4 p)
{
    return Remap(h, p.x, p.y, 0.0, 1.0) * Remap(h, p.z, p.w, 1.0, 0.0);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudVpLut(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint res = gCloudNoiseGenConstants.lutResolution;
    if (any(dispatchThreadId.xy >= uint2(res, res)))
    {
        return;
    }
    const float type = (float(dispatchThreadId.x) + 0.5) / float(res);
    const float h = (float(dispatchThreadId.y) + 0.5) / float(res);

    const float stratus = HeightBand(h, float4(0.0, 0.05, 0.14, 0.24));
    const float stratocumulus = HeightBand(h, float4(0.0, 0.05, 0.38, 0.58));
    const float cumulus = HeightBand(h, float4(0.0, 0.05, 0.74, 1.0));
    const float t = type * 2.0;
    const float top = (type < 0.5)
        ? lerp(stratus, stratocumulus, smoothstep(0.0, 1.0, t))
        : lerp(stratocumulus, cumulus, smoothstep(0.0, 1.0, t - 1.0));

    const float bottomWidth = lerp(0.03, 0.35, type);
    const float bottom = pow(saturate(h / bottomWidth), lerp(1.0, 1.6, type));

    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gCloudNoiseGenConstants.vpLutUavIndex;
    output[dispatchThreadId.xy] = float4(top, bottom, 0.0, 1.0);
}

// ===== cirrus テクスチャ(2022 p65: cr_streaky / cr_wispy / cr_round) =====

// zen-shader-optimization: O1 一度きりのノイズ焼き込み。O3 だと PSO 生成(ドライバのコンパイル)が 63ms→7.9s(RTX 3070、2026-10-06)で GPU 時間は変わらない。descriptor index は定数バッファの固定位置 = 一様(O1 の nonuniform 落ちの対象外)
[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudCirrusTex(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint res = gCloudNoiseGenConstants.cirrusResolution;
    if (any(dispatchThreadId.xy >= uint2(res, res)))
    {
        return;
    }
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) / float(res);
    // streaky: x 方向へ引き伸ばした筋。
    const float streak = TilingPerlinFbm(float3(uv.x, uv.y * 8.0, 0.41), 2, 4, 0xC1FF0505u);
    const float streakMask = TilingPerlinFbm(float3(uv, 0.83), 3, 2, 0xC1FF0606u);
    const float streaky = Remap(streak, 0.5, 0.9, 0.0, 1.0) * Remap(streakMask, 0.3, 0.8, 0.0, 1.0);
    // wispy: curl で乱した Perlin。
    const float3 curl = TilingCurl3D(float3(uv, 0.2), 2, 0x1234ABCDu);
    const float wisp = TilingPerlinFbm(float3(uv + curl.xy * 0.03, 0.57), 4, 4, 0xC1FF0707u);
    const float wispy = Remap(wisp, 0.45, 0.85, 0.0, 1.0);
    // round: Worley の粒を低周波マスクで塊に(cirrocumulus)。
    const float puff = TilingWorleyFbm(float3(uv, 0.61), 20, 0xA17C0C0Cu);
    const float puffMask = TilingPerlinFbm(float3(uv, 0.29), 3, 3, 0xA17C0D0Du);
    const float round = Remap(puff, 0.45, 0.85, 0.0, 1.0) * Remap(puffMask, 0.4, 0.75, 0.0, 1.0);

    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gCloudNoiseGenConstants.cirrusUavIndex;
    output[dispatchThreadId.xy] = float4(streaky, wispy, round, 1.0);
}

// ===== NDF 生成器(2022 p69-71: ノイズと勾配の合成で時間進化。毎フレーム) + Influence NDF ブレンド =====
//   ndfA = (coverage, bottomType, topType, minHeight01), ndfB = (maxHeight01, cirrusCoverage, cirrusType, 0)

[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudNdfGenerate(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const CloudNoiseGenPassConstants g = gCloudNoiseGenConstants;
    const uint res = g.ndfResolution;
    if (any(dispatchThreadId.xy >= uint2(res, res)))
    {
        return;
    }
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) / float(res);
    const float t = g.evolutionTime;

    // 気団の重なり(低周波)と個々の雲の足跡(高周波)。第 3 軸に時間を与えて進化させる(2022 p70)。
    const float mass = TilingPerlinFbm(float3(uv, frac(t * 0.005)), 2, 3, 0xA5A5A5A5u);
    const float footprint = TilingPerlinFbm(float3(uv, frac(t * 0.011)), 6, 4, 0x5A5A5A5Au);
    const float region = Remap(mass, 0.30, 0.65, 0.0, 1.0);
    float coverage = region * (0.35 + 0.65 * Remap(footprint, 0.25, 0.8, 0.0, 1.0));
    coverage = saturate(coverage * g.coverageScale + g.coverageBias);

    // 大きな塊ほど積雲(top type 高)、底は概ね濃いが塊の芯で千切れる(bottom type)。
    const float typeNoise = TilingPerlinFbm(float3(uv, frac(t * 0.003) + 0.37), 2, 2, 0x3C3C3C3Cu);
    const float topType = saturate(lerp(typeNoise, region, 0.5) + g.typeBias);
    const float bottomType = saturate(0.15 + 0.35 * Remap(mass, 0.5, 0.8, 0.0, 1.0) + g.bottomTypeBias);

    // 高さ: 雲底は概ね一定、雲頂は質量に応じて持ち上がる(2022 p20)。
    const float heightNoise = TilingPerlinFbm(float3(uv, 0.71), 3, 2, 0x77777777u);
    const float minHeight = saturate(g.minHeight01 + (heightNoise - 0.5) * 0.1 * g.heightVariation);
    const float maxHeight = saturate(lerp(g.minHeight01 + 0.15, g.maxHeight01, saturate(region * 1.2)) + (footprint - 0.5) * 0.2 * g.heightVariation);

    // cirrus(2.5D NDF): 別の低周波場。
    const float cirrusNoise = TilingPerlinFbm(float3(uv + 0.13, frac(t * 0.002) + 0.19), 1, 3, 0xC1C1C1C1u); // uv×0.5 は非タイル(継ぎ目)になる
    const float cirrusCoverage = saturate(Remap(cirrusNoise, 0.3, 0.8, 0.0, 1.0) * g.cirrusCoverage);
    const float cirrusType = saturate(g.cirrusType + (TilingPerlinFbm(float3(uv, 0.91), 2, 2, 0xC2C2C2C2u) - 0.5) * 0.3);

    float4 a = float4(coverage, bottomType, topType, minHeight);
    float4 b = float4(maxHeight, cirrusCoverage, cirrusType, 0.0);

    // Influence NDF(2022 p74-76): マスク領域だけ外部の手描き NDF へ置き換える。
    if (g.influenceAIndex != 0xFFFFFFFF && g.influenceBIndex != 0xFFFFFFFF)
    {
        Texture2D<float4> infA = (DescriptorHandle<Texture2D<float4>>)g.influenceAIndex;
        Texture2D<float4> infB = (DescriptorHandle<Texture2D<float4>>)g.influenceBIndex;
        const float4 ia = infA.SampleLevel(gNoiseGenLinearWrapSampler, uv, 0.0);
        const float4 ib = infB.SampleLevel(gNoiseGenLinearWrapSampler, uv, 0.0);
        const float mask = saturate(ib.a * g.influenceStrength);
        a = lerp(a, ia, mask);
        b = lerp(b, float4(ib.rgb, 0.0), mask);
    }

    RWTexture2D<float4> outA = (DescriptorHandle<RWTexture2D<float4>>)g.ndfAUavIndex;
    RWTexture2D<float4> outB = (DescriptorHandle<RWTexture2D<float4>>)g.ndfBUavIndex;
    outA[dispatchThreadId.xy] = a;
    outB[dispatchThreadId.xy] = b;
}

// ===== NDF の mip 生成(2x2 箱フィルタ。NDF はタイルするので端も wrap で平均) =====
[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudNdfDownsample(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 dst = dispatchThreadId.xy;
    const uint res = gCloudNoiseGenConstants.ndfDstResolution;
    if (any(dst >= res))
    {
        return;
    }
    Texture2D<float4> srcA = (DescriptorHandle<Texture2D<float4>>)gCloudNoiseGenConstants.ndfSrcAIndex;
    Texture2D<float4> srcB = (DescriptorHandle<Texture2D<float4>>)gCloudNoiseGenConstants.ndfSrcBIndex;
    RWTexture2D<float4> dstA = (DescriptorHandle<RWTexture2D<float4>>)gCloudNoiseGenConstants.ndfAUavIndex;
    RWTexture2D<float4> dstB = (DescriptorHandle<RWTexture2D<float4>>)gCloudNoiseGenConstants.ndfBUavIndex;
    const uint2 base = dst * 2u;
    float4 a = 0.0;
    float4 b = 0.0;
    [unroll]
    for (uint dy = 0u; dy < 2u; ++dy)
    {
        [unroll]
        for (uint dx = 0u; dx < 2u; ++dx)
        {
            const int3 p = int3(int2(base + uint2(dx, dy)), 0); // SRV は上位 mip のみの範囲 = mip 0 として Load
            a += srcA.Load(p);
            b += srcB.Load(p);
        }
    }
    dstA[dst] = a * 0.25;
    dstB[dst] = b * 0.25;
}
