// テスト専用(RendererTests の HairDensityPassTest)。密度ボリュームの光学的厚み(HairDensityOpticalDepth)と
// Dual Scattering(HairDualScattering)を任意の入力で評価して返す。参照されない限り PSO 化されない。
import ZnShaders.Shading.Hair;
import ZnShaders.Shading.HairScatter;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp

struct HairScatterTestConstants
{
    float4x4 worldToLocal;
    float3 boundsMin;
    uint volumeSrv;
    float3 boundsMax;
    uint queriesSrv;     // raw: float4[2 × queryCount](0: 受光点 xyz / 1: 向き xyz)
    uint resultsUav;     // RW raw: float[queryCount](光学的厚み)
    uint queryCount;
    uint mode;           // 0 = 光学的厚み / 1 = Dual Scattering(queries = 接線, 光, 視線, (n, scatter, roughness, 0), 色)
    uint _pad0;
};
ConstantBuffer<HairScatterTestConstants> gHairScatterTest : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairScatterQuery(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairScatterTest.queryCount)
    {
        return;
    }
    ByteAddressBuffer queries = (DescriptorHandle<ByteAddressBuffer>)gHairScatterTest.queriesSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gHairScatterTest.resultsUav;
    if (gHairScatterTest.mode == 0u)
    {
        HairDensityVolume volume;
        volume.worldToLocal = gHairScatterTest.worldToLocal;
        volume.boundsMin = gHairScatterTest.boundsMin;
        volume.boundsMax = gHairScatterTest.boundsMax;
        volume.volumeSrv = gHairScatterTest.volumeSrv;
        const float3 worldPos = queries.Load<float4>(id.x * 32).xyz;
        const float3 dir = queries.Load<float4>(id.x * 32 + 16).xyz;
        results.Store(id.x * 4, asuint(HairDensityOpticalDepth(volume, gLinearClamp, worldPos, dir, 64)));
    }
    else
    {
        const float3 T = queries.Load<float4>(id.x * 80).xyz;
        const float3 L = queries.Load<float4>(id.x * 80 + 16).xyz;
        const float3 V = queries.Load<float4>(id.x * 80 + 32).xyz;
        const float4 extra = queries.Load<float4>(id.x * 80 + 48);
        const float3 color = queries.Load<float4>(id.x * 80 + 64).xyz;
        const HairBsdfParams params = MakeHairBsdfParams(color, extra.z);
        const float3 value = HairDualScattering(params, T, L, V, extra.x, extra.y);
        results.Store3(id.x * 16, asuint(value));
    }
}
