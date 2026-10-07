// テスト専用(RendererTests の SkinTransmissionTerminatorTest)。透過の厚み(太陽のカスケード SampleCascade /
// スポット ComputeSpotShadow)・表の拡散(AccumulateDirectLight)・透過(SkinTransmission)を本番と同じ関数で評価して返す
// (SubsurfaceScattering.md §8.12)。参照されない限り PSO 化されない。
import ZnShaders.Shading.SceneLighting;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp

static const uint kSkinTestCascadeMatrix = 0u; // 太陽: CPU の行列(shadowMatrices)
static const uint kSkinTestCascadeFit = 1u;    // 太陽: GPU フィットのバッファ(ShadowCascadeFit.slang のレイアウト)
static const uint kSkinTestSpot = 2u;          // スポット(透視・標準 Z)

struct SkinTransmissionTestConstants
{
    float4x4 shadowMatrix;      // world → シャドウ clip(カスケード = ortho / スポット = 透視)
    float3 diffusionDistanceWs; // 色別の拡散距離 d
    uint shadowMapSrv;
    float3 lightDir;            // 面 → 光源(単位。平行光のとき)
    float texelWorld;           // カスケード: 1 テクセルのワールド幅
    float3 viewDir;             // 面 → カメラ(単位)
    float normalBiasScale;      // カスケード: 法線オフセット = texelWorld × これ
    float3 lightPosition;       // スポット: 光源の位置
    float shadowInvResolution;
    uint queriesSrv;            // raw: float4[2 × queryCount](0: 受光点 xyz / 1: 法線 xyz)
    uint resultsUav;            // RW raw: float4[queryCount](厚み, 透過 r, 拡散 + 透過 r, 影)
    uint queryCount;
    uint mode;                  // kSkinTest*
    uint thicknessTaps;         // 1 / 4 / 9
    uint fitSrv;                // kSkinTestCascadeFit: フィットのバッファ(raw)
    float spotNormalOffset;     // スポット: 法線オフセット(ワールド)
    float spotNearZ;
    float spotRadius;           // スポット: 光の届く距離(= 透視の far)
    float _pad0;                // 16 バイトの倍数にそろえる(C++ の写しは Matrix44f で 16 バイト境界)
    float _pad1;
    float _pad2;
};
ConstantBuffer<SkinTransmissionTestConstants> gSkinTransmissionTest : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsSkinTerminatorQuery(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gSkinTransmissionTest.queryCount)
    {
        return;
    }
    ByteAddressBuffer queries = (DescriptorHandle<ByteAddressBuffer>)gSkinTransmissionTest.queriesSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gSkinTransmissionTest.resultsUav;
    const float3 worldPos = queries.Load<float4>(id.x * 32).xyz;
    const float3 N = queries.Load<float4>(id.x * 32 + 16).xyz;

    LightingPassConstants c = {};
    c.shadowFitSrv = 0xFFFFFFFFu;
    float3 L = gSkinTransmissionTest.lightDir;
    float thicknessWs;
    float shadow;
    if (gSkinTransmissionTest.mode == kSkinTestSpot)
    {
        c.spotShadowCount = 1u;
        c.spotShadowMatrices[0] = gSkinTransmissionTest.shadowMatrix;
        c.spotShadowMapIndices = uint4(gSkinTransmissionTest.shadowMapSrv, 0u, 0u, 0u);
        c.spotShadowInvResolution = gSkinTransmissionTest.shadowInvResolution;
        c.spotShadowNormalOffset = gSkinTransmissionTest.spotNormalOffset;
        c.spotShadowNearZ = gSkinTransmissionTest.spotNearZ;
        L = normalize(gSkinTransmissionTest.lightPosition - worldPos);
        shadow = ComputeSpotShadow(c, gLinearClamp, 0u, worldPos, N, gSkinTransmissionTest.spotRadius, thicknessWs,
            gSkinTransmissionTest.thicknessTaps);
    }
    else
    {
        if (gSkinTransmissionTest.mode == kSkinTestCascadeFit)
        {
            c.shadowFitSrv = gSkinTransmissionTest.fitSrv;
        }
        else
        {
            c.shadowMatrices[0] = gSkinTransmissionTest.shadowMatrix;
            c.shadowTexelSizes = float4(gSkinTransmissionTest.texelWorld, 0.0, 0.0, 0.0);
        }
        c.shadowMapIndices = uint4(gSkinTransmissionTest.shadowMapSrv, 0u, 0u, 0u);
        c.shadowInvResolution = gSkinTransmissionTest.shadowInvResolution;
        c.shadowNormalBiasScale = gSkinTransmissionTest.normalBiasScale;
        float coverage;
        shadow = SampleCascade(c, gLinearClamp, 0u, worldPos, N, coverage, thicknessWs, gSkinTransmissionTest.thicknessTaps);
    }

    SkinLightParams skin = NoSkinLightParams();
    skin.diffusionDistanceWs = gSkinTransmissionTest.diffusionDistanceWs;
    skin.transmissionScale = 1.0;
    skin.shadowThicknessScale = 1.0;

    const float3 V = gSkinTransmissionTest.viewDir;
    // 表の拡散は影を掛けない(球の明るい側は遮られていない。グレージングでの自己影 = 深度バイアスの話は別)。
    float3 sssIrradiance = float3(0.0, 0.0, 0.0);
    AccumulateDirectLight(N, V, L, saturate(dot(N, V)), float3(0.0, 0.0, 0.0), float3(0.028, 0.028, 0.028),
        0.25, 0.3, 0.0, float3(1.0, 1.0, 1.0), sssIrradiance);
    const float3 transmission = SkinTransmission(skin, N, V, L, thicknessWs, 0.0, float3(1.0, 1.0, 1.0));
    sssIrradiance += transmission;
    results.Store4(id.x * 16, asuint(float4(thicknessWs, transmission.r, sssIrradiance.r, shadow)));
}
