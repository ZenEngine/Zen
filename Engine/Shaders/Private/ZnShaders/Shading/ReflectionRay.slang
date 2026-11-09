module "ZnShaders.Shading.ReflectionRay";
// 反射レイの生成と、resolve の重みに使う GGX の量(正典)。スクリーン空間反射(Ssr)と RT 反射(Reflections)が
// 同じ方向・同じ pdf でレイを作り、同じ resolve(近傍の D_local / pdf_neighbor の比推定)へ流す
// (Docs/Design/RayTracedReflectionsImplementationPlan.md D3)。
import ZnShaders.Core.Math;     // PI
import ZnShaders.Core.Sampling; // SampleGgxVndf / SmithG1 / BuildOrthonormalBasis / InterleavedGradientNoise

/** GGX の法線分布 D。 */
public float ReflectionGgxD(float noh, float alpha)
{
    const float a2 = alpha * alpha;
    const float d = noh * noh * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1.0e-7);
}

/** VNDF サンプルの L 方向 pdf = D·G1 / (4·NoV)。 */
public float ReflectionVndfPdf(float noh, float nov, float alpha)
{
    return ReflectionGgxD(noh, alpha) * SmithG1(alpha, nov) / max(4.0 * nov, 1.0e-7);
}

/**
* 画素 pixel の反射レイの方向。stochastic かつ粗さ > 0.02 なら GGX VNDF サンプル([Heitz 2018]。乱数は画素とフレーム位相の
* IGN)、それ以外はミラー方向(pdf = 1)。面の下へ向かう方向も返す(棄却は呼び出し側)。
*/
public float3 SampleReflectionDirection(int2 pixel, uint frameIndex, bool stochastic, float3 normal, float3 view, float roughness,
    out float pdf)
{
    const float2 u = float2(InterleavedGradientNoise(float2(pixel), frameIndex % 64),
        InterleavedGradientNoise(float2(pixel.yx), (frameIndex * 3 + 1) % 64));
    return SampleReflectionDirectionWithRandom(u, stochastic, normal, view, roughness, pdf);
}

/** 同上。乱数 u ∈ [0,1)² を呼び手が渡す(SSR のブルーノイズなど)。 */
public float3 SampleReflectionDirectionWithRandom(float2 u, bool stochastic, float3 normal, float3 view, float roughness, out float pdf)
{
    pdf = 1.0;
    if (stochastic && roughness > 0.02)
    {
        const float alpha = max(roughness * roughness, 1.0e-3);
        float3 tangent;
        float3 bitangent;
        BuildOrthonormalBasis(normal, tangent, bitangent);
        const float3 viewTangent = float3(dot(view, tangent), dot(view, bitangent), dot(view, normal));
        const float3 halfTangent = SampleGgxVndf(viewTangent, alpha, u);
        const float3 halfWorld = tangent * halfTangent.x + bitangent * halfTangent.y + normal * halfTangent.z;
        const float noh = saturate(dot(normal, halfWorld));
        const float nov = saturate(dot(normal, view));
        pdf = ReflectionVndfPdf(noh, nov, alpha);
        return reflect(-view, halfWorld);
    }
    return reflect(-view, normal);
}
