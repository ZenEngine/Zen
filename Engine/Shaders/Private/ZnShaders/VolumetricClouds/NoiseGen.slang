// 雲ノイズの起動時ベイク(全てタイル可能)。Nubis2/3 の Skies VP 法準拠:
//   CsCloudNoiseComposite : 128^3 RGBA8 の「ノイズ合成」テクスチャ。
//       R = wispy 低周波(Perlin fbm)          … lerp(R, G, dimensionalProfile) が wispy_noise
//       G = wispy 高周波(Perlin fbm ×2 周波数)
//       B = billowy 低周波(Perlin-Worley)     … lerp(B*0.3, A*0.3, pow(dp,0.25)) が billowy_noise
//       A = billowy 高周波(1-Worley fbm)
//     (資料 "NUBIS EVOLVED" のスライドに材料として Perlin-Worley / 1-Worley / Perlin が明記)
//   CsCloudWeatherMap : 512^2 RGBA8 の NDF(Nubis Data Fields)。
//       R = coverage, G = bottom type, B = top type, A = 高さ変化(雲頂の持ち上げ)
// 一度だけ実行して永続テクスチャへ書く。MIP はスーパーサンプル平均で焼く(距離 MIP サンプル用)。

// パス定数(b2)。2 エントリで共有する(1 ファイル 1 つの b2 が規約)。
struct CloudNoiseGenPassConstants
{
    uint noiseUavIndex;   // 128^3 RGBA8 の UAV(outputMip の)
    uint weatherUavIndex; // 512^2 RGBA8 の UAV
    uint noiseResolution; // MIP0 の解像度
    uint weatherResolution;
    uint outputMip;       // このディスパッチが書く MIP レベル
    uint pad0;
    uint pad1;
    uint pad2;
};
ConstantBuffer<CloudNoiseGenPassConstants> gCloudNoiseGenConstants : register(b2);

// ===== ハッシュ(PCG) =====

uint PcgHash(uint v)
{
    v = v * 747796405u + 2891336453u;
    const uint w = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (w >> 22u) ^ w;
}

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
                const float3 featurePoint = Hash3(WrapCell(cell + offset, frequency), seed);
                const float3 diff = float3(offset) + featurePoint - f;
                minDistSq = min(minDistSq, dot(diff, diff));
            }
        }
    }
    return 1.0 - saturate(sqrt(minDistSq)); // 反転: セル中心ほど 1(もこもこ)
}

float TilingWorleyFbm(float3 uvw, int frequency, uint seed)
{
    return TilingWorley(uvw, frequency, seed) * 0.625
         + TilingWorley(uvw, frequency * 2, seed ^ 0x68BC21EBu) * 0.25
         + TilingWorley(uvw, frequency * 4, seed ^ 0x02E5BE93u) * 0.125;
}

// ===== タイル可能 Perlin(グラディエントノイズ) =====

float3 GradientDir(uint3 cell, uint seed)
{
    const float3 v = Hash3(cell, seed) * 2.0 - 1.0;
    return normalize(v + float3(0.0001, 0.0002, 0.0003)); // 零ベクトル回避
}

float TilingPerlin(float3 uvw, int frequency, uint seed)
{
    const float3 p = uvw * float(frequency);
    const int3 cell = int3(floor(p));
    const float3 f = p - floor(p);
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0); // quintic

    float corner[8];
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const int3 offset = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        const float3 grad = GradientDir(WrapCell(cell + offset, frequency), seed);
        corner[i] = dot(grad, f - float3(offset));
    }
    const float x0 = lerp(lerp(corner[0], corner[1], u.x), lerp(corner[2], corner[3], u.x), u.y);
    const float x1 = lerp(lerp(corner[4], corner[5], u.x), lerp(corner[6], corner[7], u.x), u.y);
    return lerp(x0, x1, u.z); // [-1,1] 程度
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
        freq *= 2; // 周期が整数倍ならタイル性は保たれる
    }
    // グラディエントノイズの実効振幅は ±0.35 程度で 0.5 付近に集中するため、
    // ×1.8 でコントラストを立てて [0,1] を使い切る。
    return saturate(sum / total * 1.8 * 0.5 + 0.5);
}

// ===== ノイズ場の評価(1 点) =====

// チャンネルのコントラストを立てる(fbm は平均化で 0.5 付近に集中する。density =
// sat(composite - (1-dp)) のシルエット彫りは合成値の振れ幅がすべてなので、[0,1] を使い切らせる。
// これが弱いと「彫りのない綿の塊」になる)。
float Contrast(float x, float mid, float scale)
{
    return saturate((x - mid) * scale + 0.5);
}

float4 EvalNoiseComposite(float3 uvw)
{
    // R/G: wispy(Perlin fbm。層雲の筋・ちぎれ)。周波数 2 倍で低/高。
    const float wispyLow = Contrast(TilingPerlinFbm(uvw, 4, 4, 0xC0FFEEu), 0.5, 2.6);
    const float wispyHigh = Contrast(TilingPerlinFbm(uvw, 8, 4, 0xBEEFCAFEu), 0.5, 2.6);

    // B: billowy 低周波(Perlin-Worley: Perlin の低密度域を Worley で持ち上げる)。
    const float perlinRaw = TilingPerlinFbm(uvw, 4, 4, 0xC0FFEEu);
    const float worleyLow = TilingWorleyFbm(uvw, 4, 0xDEADBEEFu);
    const float perlinWorley = Contrast(saturate(perlinRaw + (1.0 - perlinRaw) * worleyLow * 0.6), 0.62, 2.8);

    // A: billowy 高周波(1-Worley 系 fbm。TilingWorley は反転済み=セル中心 1)。
    const float worleyHigh = Contrast(TilingWorleyFbm(uvw, 8, 0x0BAD5EEDu), 0.45, 2.4);

    return float4(wispyLow, wispyHigh, perlinWorley, worleyHigh);
}

// MIP テクセル = 連続ノイズ場のスーパーサンプル平均(箱フィルタ)。
uint MipSampleSpread(uint mip)
{
    return min(1u << mip, 4u);
}

// ===== エントリ =====

[numthreads(8, 8, 8)]
[shader("compute")]
void CsCloudNoiseComposite(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint mip = gCloudNoiseGenConstants.outputMip;
    const uint res = gCloudNoiseGenConstants.noiseResolution >> mip;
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
                sum += EvalNoiseComposite((float3(dispatchThreadId) + sub) * invRes);
            }
        }
    }
    const float4 result = sum / float(spread * spread * spread);

    DescriptorHandle<RWTexture3D<float4>> outputHandle =
        (DescriptorHandle<RWTexture3D<float4>>)gCloudNoiseGenConstants.noiseUavIndex;
    RWTexture3D<float4> output = outputHandle;
    output[dispatchThreadId] = result;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudWeatherMap(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint res = gCloudNoiseGenConstants.weatherResolution;
    if (any(dispatchThreadId.xy >= uint2(res, res)))
    {
        return;
    }
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) / float(res);

    // NDF(手続き的な代替。本来はアーティストが描く 2D マップ)。
    // 実際の空は「大きな雲塊 + 広い晴れ間」: 1 つの低周波質量場 m から相関を持たせて導出する。
    //   R = coverage: m をしきい値で刈り込み、まばらな雲塊にする(全域>0 の一枚層にしない)
    //   G = bottom type: 雲底は層雲寄りで平ら
    //   B = top type: 質量が大きい塊ほど積雲的な塔状の頂へ
    //   A = 高さ変化: 塊の中心(質量が濃い)ほど雲頂が高い=タワーは塊の芯にだけ立つ
    const float mass = TilingPerlinFbm(float3(uv, 0.37), 2, 4, 0xA5A5A5A5u); // 8km 級の質量場
    const float detailFbm = TilingPerlinFbm(float3(uv, 0.71), 5, 3, 0x5A5A5A5Au); // 縁の不規則さ

    // coverage: 質量場を刈り込んで塊化。縁は高めの周波数で不規則に食い込ませる。
    const float edgeErosion = (detailFbm - 0.5) * 0.18;
    const float coverage = saturate((mass + edgeErosion - 0.52) / 0.30);

    const float bottomType = saturate(0.15 + (detailFbm - 0.5) * 0.3);            // 雲底はほぼ平ら
    const float topType = saturate((mass - 0.50) / 0.28);                          // 大きい塊ほど積雲の頂
    const float heightVariation = saturate((mass - 0.54) / 0.28) * (0.7 + 0.3 * detailFbm); // 芯だけ高い

    DescriptorHandle<RWTexture2D<float4>> outputHandle =
        (DescriptorHandle<RWTexture2D<float4>>)gCloudNoiseGenConstants.weatherUavIndex;
    RWTexture2D<float4> output = outputHandle;
    output[dispatchThreadId.xy] = float4(coverage, bottomType, topType, heightVariation);
}
