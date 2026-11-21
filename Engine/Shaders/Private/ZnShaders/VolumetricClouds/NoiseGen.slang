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

// 丸い房の Worley: 1 - 距離²(頂が平らで溝が細い)。半分 / 基底 / 2 倍の周波数を weights で重ねる(z = 0 なら 2 倍は読まない)。frequency は偶数。
float TilingWorleyRound(float3 uvw, int frequency, uint seed)
{
    const float d = 1.0 - TilingWorley(uvw, frequency, seed);
    return 1.0 - d * d;
}

float TilingWorleyClustered(float3 uvw, int frequency, float3 weights, uint seed)
{
    float sum = TilingWorleyRound(uvw, frequency / 2, seed) * weights.x
              + TilingWorleyRound(uvw, frequency, seed ^ 0x68BC21EBu) * weights.y;
    if (weights.z > 0.0)
    {
        sum += TilingWorleyRound(uvw, frequency * 2, seed ^ 0x02E5BE93u) * weights.z;
    }
    return sum;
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
        // 2022 p33 の 4 チャンネルに合わせる。埋め込み画像(128² ×4)と、この式の CPU 再現(8 断面)を、同じ 1px のぼかしを
        // かけて並べ、「各行・列で値が中央値を往復する回数」が揃うよう周波数と重みを決めた:
        //   資料 R / G / B / A = 3.9 / 5.1 / 8.6 / 9.9、この式 = 3.7 / 4.9 / 8.6 / 9.8(128 テクセル幅あたり)。
        //   R = Perlin-Worley(Perlin 6 を、基底 12 の Worley が欠く。暗い空洞の縁にも小さな凹凸が付く)
        //   G / B / A = Worley。基底セル数 10 / 24 / 30 = R → G → B → A の順に細かい。
        // Worley は「平らな頂と細い暗い溝」の形(1 - 距離²)で、半分・基底・2 倍を重ねる(粒が均一に並ばず、
        // 大きさの揃わない房のかたまりになる)。A の 2 倍(60 セル)は 128^3 で折り返すので重ねない。
        const float perlinLo = TilingPerlinFbm(uvw, 6, 5, 0xC0FFEEu);
        const float lump = TilingWorleyClustered(uvw, 12, float3(0.3, 0.5, 0.2), 0xDEADBEEFu);
        const float cavity = (1.0 - lump) * 0.7;
        const float perlinWorley = saturate((perlinLo - cavity) / (1.0 - cavity));
        const float worleyG = TilingWorleyClustered(uvw, 10, float3(0.2, 0.55, 0.25), 0x0BAD5EEDu);
        const float worleyB = TilingWorleyClustered(uvw, 24, float3(0.2, 0.55, 0.25), 0x51ED270Bu);
        const float worleyA = TilingWorleyClustered(uvw, 30, float3(0.25, 0.75, 0.0), 0x2F0B4A39u);
        // 値域を揃える: 4 チャンネルとも 5 / 95 パーセンタイルが 0.3 / 0.9 になるよう広げる(CPU 再現の 8 断面で測った
        // 素の値 = R 0.108〜0.593、G 0.489〜0.869、B 0.470〜0.866、A 0.433〜0.901)。
        // 密度は saturate(composite - (1 - dp)) で、dp は Vertical Profile(p22 / p26 の実測で 0.5〜0.75)× coverage。
        //   - 芯(dp ≈ 0.6)ではしきい値 0.4 → ノイズの大半が残り、暗い所だけ穴になる。
        //   - 縁(dp ≈ 0.3)ではしきい値 0.7 → 明るい房だけが残る。
        return float4(
            saturate(Remap(perlinWorley, -0.134, 0.674, 0.0, 1.0)),
            saturate(Remap(worleyG, 0.299, 0.932, 0.0, 1.0)),
            saturate(Remap(worleyB, 0.272, 0.932, 0.0, 1.0)),
            saturate(Remap(worleyA, 0.199, 0.980, 0.0, 1.0)));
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
// TopType LUT: 2022 p22 の図を 10×20 の格子で読み取った値に合わせた形。
//   - 高さ 0.25 未満はどの type も 1(雲底の濃い部分)。
//   - 雲頂の切れる高さは type で上がる: stratus 0.29 → stratocumulus 0.45〜0.59 → (段差) → cumulus 0.85〜1.0。
//   - 切れる手前は 1 ではなく 0.3〜0.75 の灰色。**ここが 1 だと雲頂をノイズが削れない**(密度 = saturate(noise - (1 - dp)))。
//     低い type は雲頂へ向けてほぼ線形に下がり、積雲は 0.72 前後の棚を持ってから下がる。

static const float kTopTypeBaseHeight = 0.25;

/** type(0.05 刻みの中心 0.05, 0.15, …, 0.95)ごとの雲頂の切れる高さ(p22 の読み取り値)。 */
float TopTypeCutHeight(float type)
{
    static const float kCut[10] = { 0.29, 0.45, 0.55, 0.59, 0.85, 0.90, 0.95, 1.0, 1.0, 1.0 };
    const float x = clamp((type - 0.05) * 10.0, 0.0, 9.0);
    const uint i = min(uint(x), 8u);
    return lerp(kCut[i], kCut[i + 1u], x - float(i));
}

float TopTypeProfile(float type, float h)
{
    if (h < kTopTypeBaseHeight)
    {
        return 1.0;
    }
    const float cut = TopTypeCutHeight(type);
    const float u = saturate((h - kTopTypeBaseHeight) / max(cut - kTopTypeBaseHeight, 1.0e-3));
    const float layered = lerp(1.0, 0.25, u);                                                                   // stratus / stratocumulus
    const float towering = lerp(1.0, 0.72, smoothstep(0.0, 0.4, u)) * lerp(1.0, 0.45, smoothstep(0.65, 1.0, u)); // cumulus
    const float body = lerp(layered, towering, smoothstep(0.35, 0.5, type));
    return body * saturate((cut - h) / 0.03);
}

// BottomType LUT: 2022 p26 の図を 10×14 の格子で読み取った値(type の列 × 高さの行)。
// 図は下 27% が黒(雲なし)で、その上から始まる。黒い帯の上端を雲底(h = 0)として 0.27〜1 を 0〜1 に写した。
//   - type 0(濃い底)でも雲底の直上は 0.6 前後で、頂へ向けて 0.89 までなだらかに上がり続ける。**1 には張り付かない**。
//   - type 1(千切れた底)は雲底から頂までほぼ一定の勾配。
// 雲底のすぐ上で 1 に張り付く形にすると、coverage の高い雲の底が高さ方向に密度変化のない板になり、ノイズが削れず、
// 同じ高さで水平に切れた暗い棚が並ぶ(密度 = saturate(noise - (1 - dp)))。
// 仮定: Top Type の図(p22)とは高さ軸を共有しないと読んだ(共有すると type 0 の stratus が存在できない)。
static const float kBottomLutBlackHeight = 0.27; // 図の黒い帯の上端
static const float kBottomLutRowStep = 0.05;     // 行の間隔(図の高さ軸)
static const float kBottomLutFirstRow = 0.275;

float BottomTypeRow(uint row, float type)
{
    static const float kTable[14][10] = {
        { 0.11, 0.07, 0.06, 0.03, 0.02, 0.01, 0.00, 0.00, 0.00, 0.00 },
        { 0.59, 0.52, 0.48, 0.41, 0.37, 0.31, 0.27, 0.23, 0.17, 0.15 },
        { 0.73, 0.69, 0.64, 0.59, 0.54, 0.49, 0.44, 0.40, 0.34, 0.31 },
        { 0.76, 0.72, 0.68, 0.64, 0.60, 0.55, 0.51, 0.48, 0.42, 0.39 },
        { 0.77, 0.74, 0.71, 0.67, 0.64, 0.60, 0.56, 0.52, 0.48, 0.45 },
        { 0.80, 0.76, 0.74, 0.70, 0.67, 0.64, 0.60, 0.57, 0.52, 0.51 },
        { 0.82, 0.78, 0.77, 0.73, 0.71, 0.68, 0.65, 0.62, 0.58, 0.56 },
        { 0.82, 0.80, 0.79, 0.76, 0.74, 0.71, 0.69, 0.66, 0.64, 0.62 },
        { 0.84, 0.82, 0.81, 0.80, 0.78, 0.76, 0.74, 0.73, 0.71, 0.68 },
        { 0.85, 0.84, 0.83, 0.81, 0.80, 0.78, 0.76, 0.75, 0.73, 0.73 },
        { 0.86, 0.85, 0.84, 0.83, 0.82, 0.81, 0.80, 0.79, 0.77, 0.76 },
        { 0.87, 0.86, 0.86, 0.85, 0.84, 0.83, 0.82, 0.82, 0.80, 0.80 },
        { 0.89, 0.87, 0.87, 0.86, 0.86, 0.85, 0.85, 0.84, 0.83, 0.82 },
        { 0.89, 0.89, 0.89, 0.88, 0.88, 0.87, 0.87, 0.87, 0.86, 0.86 } };
    const float x = clamp((type - 0.05) * 10.0, 0.0, 9.0);
    const uint i = min(uint(x), 8u);
    return lerp(kTable[row][i], kTable[row][i + 1u], x - float(i));
}

float BottomTypeProfile(float type, float h)
{
    const float figureHeight = lerp(kBottomLutBlackHeight, 1.0, h);
    const float y = clamp((figureHeight - kBottomLutFirstRow) / kBottomLutRowStep, 0.0, 13.0);
    const uint row = min(uint(y), 12u);
    const float value = lerp(BottomTypeRow(row, type), BottomTypeRow(row + 1u, type), y - float(row));
    return value * saturate((figureHeight - kBottomLutBlackHeight) / (kBottomLutFirstRow - kBottomLutBlackHeight));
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

    const float top = TopTypeProfile(type, h);

    const float bottom = BottomTypeProfile(type, h);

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

// 足跡ノイズ(値域 ≈ 0.25〜0.75・中央 0.5)のうち雲になるしきい値。上げると雲が減る。
// 0.50 では小さい雲がまばらに散る。0.46 で空の半分前後を雲が覆い、隣の足跡がつながって大きな塊になる。
static const float kNdfFootprintThreshold = 0.46;
// coverage が 0→1 に上がる足跡ノイズの幅。狭いとノイズが削る帯が無くなり、滑らかな塊のままになる。
static const float kNdfEdgeWidth = 0.20;
// 雲頂の高さ・種類が 0→1 に上がる幅(縁より広い)。
static const float kNdfDomeWidth = 0.28;
// 縁での雲の厚さ(NDF 高度範囲の 0..1)と、縁で雲底を持ち上げる量(同)。持ち上げ < 厚さ にする。
static const float kNdfEdgeThickness = 0.2;
static const float kNdfBaseLift = 0.12;
// 雲の最小の厚さ(同)。
static const float kNdfMinThickness = 0.03;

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

    // 雲の形は NDF が決める(2022 p30/p35: ノイズを掛ける前の dimensional profile が既に離れた雲の塊。
    // p70 の生成器の天候マップは黒地 = coverage 0 の空に雲の足跡が散る)。coverage は
    //   0 の空 → 縁(ノイズが削る帯) → 1 の芯
    // の 3 つを持たせる。空全体を薄く覆う coverage にすると、形を決めるのが 3D ノイズのしきい値になり、
    // 輪郭が低周波ノイズの等値面(丸くぼけた塊)になる。
    // 気団(低周波)は雲の出る地域を選び、足跡(1 タイルに 8 セル ≈ 2km)が個々の雲。第 3 軸の時間で進化(2022 p70)。
    const float mass = TilingPerlinFbm(float3(uv, frac(t * 0.005)), 2, 3, 0xA5A5A5A5u);
    const float footprint = TilingPerlinFbm(float3(uv, frac(t * 0.011)), 8, 4, 0x5A5A5A5Au);
    const float region = saturate(Remap(mass, 0.34, 0.46, 0.0, 1.0));
    // 天候の coverageBias は足跡のしきい値を動かす(雲の数と大きさ)。coverageScale は芯の濃さ。
    const float footprintLow = kNdfFootprintThreshold - g.coverageBias * 0.25;
    const float core = saturate(Remap(footprint, footprintLow, footprintLow + kNdfEdgeWidth, 0.0, 1.0)) * region;
    const float coverage = saturate(core * g.coverageScale);
    // 芯に向かって 0→1(雲頂の高さと種類に使う。縁より広い幅で上がる = 塊の中央が高いドーム)。
    const float dome = saturate(Remap(footprint, footprintLow, footprintLow + kNdfDomeWidth, 0.0, 1.0)) * region;

    // 大きな塊の芯ほど積雲(top type 高)。底は概ね濃い(bottom type 低)。
    const float typeNoise = TilingPerlinFbm(float3(uv, frac(t * 0.003) + 0.37), 2, 2, 0x3C3C3C3Cu);
    const float topType = saturate(0.55 + 0.4 * (dome - 0.5) + 0.3 * (typeNoise - 0.5) + g.typeBias);
    const float bottomType = saturate(0.25 + 0.25 * Remap(mass, 0.5, 0.8, 0.0, 1.0) + g.bottomTypeBias);

    // 高さ: 雲底は概ね一定、雲頂は芯に向かって持ち上がる(2022 p20)。
    const float heightNoise = TilingPerlinFbm(float3(uv, 0.71), 3, 2, 0x77777777u);
    // 雲底は芯で最も低く、縁へ向かって持ち上げる(kNdfBaseLift)。雲底が塊全体で同じ高さだと、横から見た下面が
    // 一直線の棚になる(雲頂に房を足しても下面は揃ったまま)。2022 p35(ノイズ前)の塊は下面も丸い。
    const float baseHeight = g.minHeight01 + (heightNoise - 0.5) * 0.1 * g.heightVariation;
    // 雲頂は縁(薄い)→ 芯(maxHeight01)。縁の厚さは上限を超えない(薄い雲の設定で雲頂が上限を超えて芯ほど低くなるのを防ぐ)。
    const float edgeTop = min(g.minHeight01 + kNdfEdgeThickness, g.maxHeight01);
    const float baseLift = min(kNdfBaseLift, (edgeTop - g.minHeight01) * 0.6); // 縁でも厚さを残す
    // 高さノイズを足した後で範囲に収める: 雲頂は上限(maxHeight01)を超えず、雲底より kNdfMinThickness 以上高い
    // (雲頂 ≤ 雲底の列は密度評価で丸ごと消え、薄い層の設定で穴になる)。
    const float minHeight = clamp(baseHeight + (1.0 - dome) * baseLift, 0.0, max(g.maxHeight01 - kNdfMinThickness, 0.0));
    const float maxHeight = clamp(lerp(edgeTop, g.maxHeight01, sqrt(dome)) + (heightNoise - 0.5) * 0.2 * g.heightVariation,
        minHeight + kNdfMinThickness, max(g.maxHeight01, minHeight + kNdfMinThickness));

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

    // ndfB.a = 大域ノイズ(読む側が回転 + 引き伸ばして読み、タイルの繰り返しを崩すずらしの向きに使う。Common.slang の SampleCloudNdf)。
    b.a = TilingPerlinFbm(float3(uv, 0.53), 2, 2, 0x4D414352u);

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
