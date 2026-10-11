// テスト専用(RendererTests の ReflectionProbeComposition / GiProbeVolumeSampling / GiProbeVolumeIsotropic)。環境光の共有関数(SceneLighting)を、
// 手で置いたプローブレコード・GI ボリューム(格子・ブリック・プール)・入力の並びで評価する。
// 1 スレッド = 1 標本(位置・法線・方向・粗さ・GI の重み・空可視率)。参照されない限り PSO 化されない。
import ZnShaders.Shading.SceneLighting;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(静的サンプラの正典)

struct AmbientLightingTestConstants
{
    LightingPassConstants lighting; // 反射プローブ・空 SH・GI ボリュームの欄を使う
    uint samplesSrv;                // ByteAddressBuffer: 標本 48B × count(下の読み方)
    uint resultUav;                 // RWByteAddressBuffer: float4 × 2(32B)× count(各入口の出力)
    uint count;
    uint _pad0;
    float4 skyIrradiance;           // 反射プローブ: 空の拡散の基底(rgb)
    float4 skySpecular;             // 反射プローブ: 空の鏡面の基底(rgb)
};
ConstantBuffer<AmbientLightingTestConstants> gAmbientLightingTest : register(b2);

// 標本: [0] float3 位置 + 粗さ / [16] float3 法線 + GI の重み / [32] float3 方向(反射方向 or 視線)+ 空可視率。
struct TestSample
{
    float3 position;
    float roughness;
    float3 normal;
    float giVolumeWeight;
    float3 direction;
    float skyVisibility;
};

TestSample LoadTestSample(uint index)
{
    ByteAddressBuffer samples = (DescriptorHandle<ByteAddressBuffer>)gAmbientLightingTest.samplesSrv;
    const uint base = index * 48u;
    const float4 a = asfloat(samples.Load4(base + 0u));
    const float4 b = asfloat(samples.Load4(base + 16u));
    const float4 c = asfloat(samples.Load4(base + 32u));
    TestSample s;
    s.position = a.xyz;
    s.roughness = a.w;
    s.normal = b.xyz;
    s.giVolumeWeight = b.w;
    s.direction = c.xyz;
    s.skyVisibility = c.w;
    return s;
}

void StoreTestResult(uint index, float4 first, float4 second)
{
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gAmbientLightingTest.resultUav;
    results.Store4(index * 32u + 0u, asuint(first));
    results.Store4(index * 32u + 16u, asuint(second));
}

// 反射プローブの合成(EvaluateAmbientIbl)。出力 = (拡散放射照度, 0) / (鏡面放射輝度, 0)。direction = 反射方向。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsReflectionProbeTestEvaluate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gAmbientLightingTest.count)
    {
        return;
    }
    const TestSample s = LoadTestSample(dtid.x);
    float3 irradiance;
    float3 specular;
    EvaluateAmbientIbl(gAmbientLightingTest.lighting, gLinearClamp, s.position, s.normal, s.direction, s.roughness, 0xFFFFFFFFu,
        float4(0.0, 0.0, 0.0, 0.0), gAmbientLightingTest.skyIrradiance.rgb, gAmbientLightingTest.skySpecular.rgb,
        s.skyVisibility, s.giVolumeWeight, irradiance, specular);
    StoreTestResult(dtid.x, float4(irradiance, 0.0), float4(specular, 0.0));
}

// 拡散の基底(EvaluateAmbientDiffuseBase = GI ボリューム → 空 SH → 0)。出力 = (放射照度, 空可視率) / (GI の重み, 0, 0, 0)。
// direction = 面 → カメラの視線(シェード点のバイアスに使う)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsGiVolumeTestEvaluate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gAmbientLightingTest.count)
    {
        return;
    }
    const TestSample s = LoadTestSample(dtid.x);
    float skyVisibility;
    float giVolumeWeight;
    const float3 irradiance = EvaluateAmbientDiffuseBase(gAmbientLightingTest.lighting, s.position, s.normal, s.direction,
        skyVisibility, giVolumeWeight);
    StoreTestResult(dtid.x, float4(irradiance, skyVisibility), float4(giVolumeWeight, 0.0, 0.0, 0.0));
}

// フォグの環境光(EvaluateAmbientIsotropicRadiance = GI ボリューム → 空 SH → 0。面を持たない点)。
// 出力 = (立体角平均の放射輝度, 0) / (GI の重み, 0, 0, 0)。法線・方向は使わない(読んでも結果に効かないことをテストが見る)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsGiVolumeIsotropicTestEvaluate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gAmbientLightingTest.count)
    {
        return;
    }
    const TestSample s = LoadTestSample(dtid.x);
    float giVolumeWeight;
    const float3 radiance = EvaluateAmbientIsotropicRadiance(gAmbientLightingTest.lighting, s.position, giVolumeWeight);
    StoreTestResult(dtid.x, float4(radiance, 0.0), float4(giVolumeWeight, 0.0, 0.0, 0.0));
}
