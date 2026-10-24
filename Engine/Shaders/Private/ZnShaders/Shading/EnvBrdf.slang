// 環境 BRDF(split-sum 近似の第 2 項)の正典。
// Karis 2013 "Real Shading in Unreal Engine 4" の scale/bias 積分そのもの。
//   PrefilteredColor * (F0 * lut.x + lut.y)
// LUT 生成パス(Passes/EnvBrdfLut.slang)と、数値検証(ShadingTests)の両方がここを呼ぶ。
// 式を二箇所に持たないための切り出しであって、挙動は従来と同一。

module "ZnShaders.Shading.EnvBrdf";

import ZnShaders.Core.Sampling; // SampleGgxNdfHalfVector / Hammersley(正典)
import ZnShaders.Core.Math;     // PI(正典)

/** Smith 幾何減衰(IBL 用: k = a / 2。Karis の解析照明用 k = (r+1)²/8 とは異なることに注意)。 */
public float GSmithIbl(float roughness, float nDotV, float nDotL)
{
    const float a = roughness * roughness;
    const float k = a * 0.5;
    const float gV = nDotV / (nDotV * (1.0 - k) + k);
    const float gL = nDotL / (nDotL * (1.0 - k) + k);
    return gV * gL;
}

/**
* (NoV, roughness) に対する環境 BRDF の積分。x = F0 スケール、y = バイアス。
* F = 1 としたときの方向アルベド E は x + y に等しい(Schlick 分解を f0 = 1 で評価した形)。
*/
public float2 IntegrateEnvBrdf(float nDotV, float roughness, uint sampleCount)
{
    // 接空間: N = +Z。V は xz 平面に置く(等方 BRDF なので一般性を失わない)。
    const float3 v = float3(sqrt(1.0 - nDotV * nDotV), 0.0, nDotV);

    float scale = 0.0;
    float bias = 0.0;
    for (uint i = 0; i < sampleCount; ++i)
    {
        const float2 xi = Hammersley(i, sampleCount);
        const float3 h = SampleGgxNdfHalfVector(xi, roughness);
        const float3 l = 2.0 * dot(v, h) * h - v;

        const float nDotL = saturate(l.z);
        const float nDotH = saturate(h.z);
        const float vDotH = saturate(dot(v, h));
        if (nDotL > 0.0)
        {
            const float g = GSmithIbl(roughness, nDotV, nDotL);
            // pdf 打ち消し済みの可視性項: G * VoH / (NoH * NoV)
            const float gVis = g * vDotH / (nDotH * nDotV);
            const float fresnelComplement = pow(1.0 - vDotH, 5.0); // Schlick の (1 - VoH)^5

            scale += (1.0 - fresnelComplement) * gVis;
            bias += fresnelComplement * gVis;
        }
    }
    return float2(scale, bias) / float(sampleCount);
}
