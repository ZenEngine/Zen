// サンプリングユーティリティの正典(低食い違い量列 + GGX VNDF + 正規直交基底)。
// IBL プリフィルタ / EnvBRDF LUT / SSR / パストレーサなど、確率的サンプリングを行うパスが共有する。
// ローカル再定義は禁止(PI と同じ「正典を import する」規約)。
module "ZnShaders.Core.Sampling";

import ZnShaders.Core.Math; // TWO_PI

// Van der Corput 基数反転(基数 2)。ビット反転で [0,1) の低食い違い量列を得る。
public float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    bits = ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
    return float(bits) * 2.3283064365386963e-10; // / 0x100000000
}

// Hammersley 点列(i 番目 / count 点)。x = 等間隔、y = 基数反転。
public float2 Hammersley(uint i, uint count)
{
    return float2(float(i) / float(count), RadicalInverseVdC(i));
}

// 法線から接空間の正規直交基底を作る(枝なしの標準形)。
public void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    const float s = (n.z >= 0.0) ? 1.0 : -1.0;
    const float a = -1.0 / (s + n.z);
    const float m = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * m, -s * n.x);
    b = float3(m, s + n.y * n.y * a, -n.y);
}

// GGX VNDF サンプル([Heitz 2018] 可視法線分布。接空間 +Z 上、v は視線)。返り値はハーフベクトル。
public float3 SampleGgxVndf(float3 v, float alpha, float2 u)
{
    const float3 vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));
    const float lenSq = vh.x * vh.x + vh.y * vh.y;
    const float3 t1 = (lenSq > 1e-12) ? float3(-vh.y, vh.x, 0.0) * rsqrt(lenSq) : float3(1.0, 0.0, 0.0);
    const float3 t2 = cross(vh, t1);
    const float r = sqrt(u.x);
    const float phi = TWO_PI * u.y;
    const float p1 = r * cos(phi);
    float p2 = r * sin(phi);
    const float s = 0.5 * (1.0 + vh.z);
    p2 = (1.0 - s) * sqrt(max(0.0, 1.0 - p1 * p1)) + s * p2;
    const float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
    return normalize(float3(alpha * nh.x, alpha * nh.y, max(0.0, nh.z)));
}

// Smith GGX の単方向マスキング G1(VNDF の pdf 用。pdf = D·G1 / (4·NoV))。
public float SmithG1(float alpha, float nDotV)
{
    const float a2 = alpha * alpha;
    return 2.0 * nDotV / max(nDotV + sqrt(a2 + (1.0 - a2) * nDotV * nDotV), 1.0e-7);
}

// GGX(Trowbridge-Reitz)NDF の重点サンプリング(D·cosθ に比例。[Karis 2013] の split-sum 系で使う)。
// 接空間(N = +Z)のハーフベクトルを返す。alpha = roughness²。可視法線分布(VNDF)版は SampleGgxVndf。
public float3 SampleGgxNdfHalfVector(float2 xi, float roughness)
{
    const float a = roughness * roughness;
    const float phi = TWO_PI * xi.x;
    const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    return float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
}

// Interleaved Gradient Noise([Jimenez 2014])。スクリーン座標だけで決まる [0,1) の擬似乱数。
// ディザ/カーネル回転/確率的選択に使い、TAA が時間方向に均す前提。
public float InterleavedGradientNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// フレームで位相を回す版(64 フレーム周期。5.588238 は黄金比由来のオフセット)。
public float InterleavedGradientNoise(float2 pixel, uint frameIndex)
{
    return InterleavedGradientNoise(pixel + 5.588238 * float(frameIndex % 64u));
}

// PCG 系の整数ハッシュ([Jarzynski & Olano 2020])。決定的な per-cell / per-pixel シード生成用。
public uint PcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

/**
* Catmull-Rom 4×4 フィルタを双一次 9 フェッチに分解した履歴サンプル(TAA・雲の時間再投影が共有)。
* サブピクセル再サンプルの累積ぼけを防ぐ。負のローブは HDR / premultiplied の色で事故になるので 0 でクランプする。
* texelSize = 1 / テクスチャ寸法。linearClamp = 双一次・クランプのサンプラ。
*/
public float4 SampleCatmullRom9(Texture2D<float4> tex, SamplerState linearClamp, float2 uv, float2 texelSize)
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

    float4 result = 0.0;
    result += tex.SampleLevel(linearClamp, float2(texPos0.x, texPos0.y), 0) * w0.x * w0.y;
    result += tex.SampleLevel(linearClamp, float2(texPos12.x, texPos0.y), 0) * w12.x * w0.y;
    result += tex.SampleLevel(linearClamp, float2(texPos3.x, texPos0.y), 0) * w3.x * w0.y;
    result += tex.SampleLevel(linearClamp, float2(texPos0.x, texPos12.y), 0) * w0.x * w12.y;
    result += tex.SampleLevel(linearClamp, float2(texPos12.x, texPos12.y), 0) * w12.x * w12.y;
    result += tex.SampleLevel(linearClamp, float2(texPos3.x, texPos12.y), 0) * w3.x * w12.y;
    result += tex.SampleLevel(linearClamp, float2(texPos0.x, texPos3.y), 0) * w0.x * w3.y;
    result += tex.SampleLevel(linearClamp, float2(texPos12.x, texPos3.y), 0) * w12.x * w3.y;
    result += tex.SampleLevel(linearClamp, float2(texPos3.x, texPos3.y), 0) * w3.x * w3.y;
    return max(result, 0.0);
}

/**
* SampleCatmullRom9 の四隅(重みが 2 次の小さい項)を省いた 5 フェッチ版。残りの重みで正規化する。
* 再サンプルのシャープさは 9 フェッチとほぼ同じで、フェッチが 4 つ減る(既定の TAA の履歴が使う)。
*/
public float4 SampleCatmullRom5(Texture2D<float4> tex, SamplerState linearClamp, float2 uv, float2 texelSize)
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

    const float wTop = w12.x * w0.y;
    const float wLeft = w0.x * w12.y;
    const float wCenter = w12.x * w12.y;
    const float wRight = w3.x * w12.y;
    const float wBottom = w12.x * w3.y;
    float4 result = 0.0;
    result += tex.SampleLevel(linearClamp, float2(texPos12.x, texPos0.y), 0) * wTop;
    result += tex.SampleLevel(linearClamp, float2(texPos0.x, texPos12.y), 0) * wLeft;
    result += tex.SampleLevel(linearClamp, float2(texPos12.x, texPos12.y), 0) * wCenter;
    result += tex.SampleLevel(linearClamp, float2(texPos3.x, texPos12.y), 0) * wRight;
    result += tex.SampleLevel(linearClamp, float2(texPos12.x, texPos3.y), 0) * wBottom;
    return max(result / (wTop + wLeft + wCenter + wRight + wBottom), 0.0);
}
