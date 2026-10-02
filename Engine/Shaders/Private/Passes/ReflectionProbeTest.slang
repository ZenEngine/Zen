// テスト専用(RendererTests ReflectionProbeCompositionTest)。反射プローブの合成(SceneLighting.EvaluateAmbientIbl:
// 影響重み・パララックス補正・ペインターズ合成・GI ボリュームの重み)を、手で置いたプローブレコードと入力の並びで評価する。
// 1 スレッド = 1 標本(位置・法線・反射方向・粗さ・GI の重み)。参照されない限り PSO 化されない。
import ZnShaders.Shading.SceneLighting;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(静的サンプラの正典)

struct ReflectionProbeTestConstants
{
    LightingPassConstants lighting; // 反射プローブの欄だけ使う(reflectionProbeBufferIndex / reflectionProbeCount)
    uint samplesSrv;                // ByteAddressBuffer: 標本 48B × count(下の読み方)
    uint resultUav;                 // RWByteAddressBuffer: float4 拡散放射照度 + float4 鏡面放射輝度(32B)× count
    uint count;
    uint _pad0;
    float4 skyIrradiance;           // 空の拡散の基底(rgb)
    float4 skySpecular;             // 空の鏡面の基底(rgb)
};
ConstantBuffer<ReflectionProbeTestConstants> gReflectionProbeTest : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsReflectionProbeTestEvaluate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gReflectionProbeTest.count)
    {
        return;
    }
    ByteAddressBuffer samples = (DescriptorHandle<ByteAddressBuffer>)gReflectionProbeTest.samplesSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gReflectionProbeTest.resultUav;
    // 標本: [0] float3 位置 + 粗さ / [16] float3 法線 + GI の重み / [32] float3 反射方向 + 空可視率。
    const uint base = dtid.x * 48u;
    const float4 a = asfloat(samples.Load4(base + 0u));
    const float4 b = asfloat(samples.Load4(base + 16u));
    const float4 c = asfloat(samples.Load4(base + 32u));
    float3 irradiance;
    float3 specular;
    EvaluateAmbientIbl(gReflectionProbeTest.lighting, gLinearClamp, a.xyz, b.xyz, c.xyz, a.w, 0xFFFFFFFFu, float4(0.0, 0.0, 0.0, 0.0),
        gReflectionProbeTest.skyIrradiance.rgb, gReflectionProbeTest.skySpecular.rgb, c.w, b.w, irradiance, specular);
    results.Store4(dtid.x * 32u + 0u, asuint(float4(irradiance, 0.0)));
    results.Store4(dtid.x * 32u + 16u, asuint(float4(specular, 0.0)));
}
