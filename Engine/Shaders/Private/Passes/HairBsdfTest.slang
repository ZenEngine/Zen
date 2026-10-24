// テスト専用(RendererTests の HairBsdfTest)。髪の BSDF(ZnShaders.Shading.Hair)を、与えた視線・粗さ・色について
// 光の向きの全球で数値積分する(白炉テスト)。1 スレッド = 1 条件。参照されない限り PSO 化されない。
import ZnShaders.Core.Math;
import ZnShaders.Shading.Hair;

struct HairBsdfTestConstants
{
    uint casesSrv;     // ByteAddressBuffer: 条件 32B × count(下の HairBsdfTestCase)
    uint resultUav;    // RWByteAddressBuffer: 結果 48B × count(下の HairBsdfTestResult)
    uint count;
    uint steps;        // 積分の分割数(sinθL と φ のそれぞれ)
};
ConstantBuffer<HairBsdfTestConstants> gHairBsdfTest : register(b2);

struct HairBsdfTestCase
{
    float3 baseColor;
    float roughness;
    float sinThetaV;     // 視線と接線のなす角(接線に垂直な面からの仰角)の sin
    float cuticleShift;
    float _pad0;
    float _pad1;
};

struct HairBsdfTestResult
{
    float3 total;        // ∫ S dω(3 ローブの和。rgb)
    float peakSinThetaL; // φ = 0(視線と同じ側)で R ローブが最大になる sinθL
    float3 lobeIntegral; // ∫ R / ∫ TT / ∫ TRT(それぞれ緑チャネル)
    float backlitOverFrontlit; // TT の、逆光(φ = π)÷ 順光(φ = 0)の比(sinθL = −sinθV)
    float3 _pad;
    float maxValue;      // S の最大値(非有限・負の検出用)
};

[numthreads(1, 1, 1)]
[shader("compute")]
void CsHairBsdfIntegrate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairBsdfTest.count)
    {
        return;
    }
    ByteAddressBuffer cases = (DescriptorHandle<ByteAddressBuffer>)gHairBsdfTest.casesSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gHairBsdfTest.resultUav;
    const HairBsdfTestCase c = cases.Load<HairBsdfTestCase>(id.x * 32);

    HairBsdfParams params = MakeHairBsdfParams(c.baseColor, c.roughness);
    params.cuticleShift = c.cuticleShift;

    // 接線 = +X。視線は XZ 平面(φ = 0 の基準 = +Z)。
    const float3 T = float3(1.0, 0.0, 0.0);
    const float cosThetaV = sqrt(saturate(1.0 - c.sinThetaV * c.sinThetaV));
    const float3 V = float3(c.sinThetaV, 0.0, cosThetaV);

    // dω = d(sinθL) dφ(球面を「接線方向の sin」と方位角で張る)。中点則。
    const uint steps = max(gHairBsdfTest.steps, 4u);
    const float dSin = 2.0 / float(steps);
    const float dPhi = TWO_PI / float(steps);
    HairBsdfTestResult result;
    result.total = float3(0.0, 0.0, 0.0);
    result.lobeIntegral = float3(0.0, 0.0, 0.0);
    result.peakSinThetaL = 0.0;
    result.maxValue = 0.0;
    result._pad = float3(0.0, 0.0, 0.0);
    float peakR = -1.0;
    for (uint i = 0; i < steps; ++i)
    {
        const float sinThetaL = -1.0 + (float(i) + 0.5) * dSin;
        const float cosThetaL = sqrt(saturate(1.0 - sinThetaL * sinThetaL));
        for (uint j = 0; j < steps; ++j)
        {
            const float phi = (float(j) + 0.5) * dPhi;
            const float3 L = float3(sinThetaL, cosThetaL * sin(phi), cosThetaL * cos(phi));
            const HairLobes lobes = EvaluateHairLobes(params, T, L, V);
            const float3 s = lobes.r + lobes.tt + lobes.trt;
            result.total += s * (dSin * dPhi);
            result.lobeIntegral += float3(lobes.r.g, lobes.tt.g, lobes.trt.g) * (dSin * dPhi);
            result.maxValue = max(result.maxValue, max(s.r, max(s.g, s.b)));
        }
        // R の縦方向のピーク(φ = 0)。
        const float3 front = float3(sinThetaL, 0.0, cosThetaL);
        const float r = EvaluateHairLobes(params, T, front, V).r.g;
        if (r > peakR)
        {
            peakR = r;
            result.peakSinThetaL = sinThetaL;
        }
    }
    // TT: 逆光 ÷ 順光(縦方向のローブの中心で比べる)。
    {
        const float sinThetaL = c.cuticleShift - c.sinThetaV;
        const float cosThetaL = sqrt(saturate(1.0 - sinThetaL * sinThetaL));
        const float back = EvaluateHairLobes(params, T, float3(sinThetaL, 0.0, -cosThetaL), V).tt.g;
        const float front = EvaluateHairLobes(params, T, float3(sinThetaL, 0.0, cosThetaL), V).tt.g;
        result.backlitOverFrontlit = back / max(front, 1e-12);
    }
    results.Store<HairBsdfTestResult>(id.x * 48, result);
}
