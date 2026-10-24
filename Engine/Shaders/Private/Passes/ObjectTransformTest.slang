// テスト専用(RendererTests の ObjectTransformTest)。マテリアルのオブジェクトの文脈の変換(ZenMaterial の
// WorldToObject* / ObjectToWorld* / InverseLinear。Docs/Design/MaterialObjectContext.md)を、与えた行列と点で評価する。
// 1 スレッド = 1 条件。参照されない限り PSO 化されない。
import ZnShaders.Scene.ZenMaterial;

struct ObjectTransformTestConstants
{
    uint casesSrv;  // ByteAddressBuffer: 条件 64B × count(行 0..2 の float4 + 点 float4)
    uint resultUav; // RWByteAddressBuffer: 結果 48B × count(下の 3 つの float4)
    uint count;
    uint _pad0;
};
ConstantBuffer<ObjectTransformTestConstants> gObjectTransformTest : register(b2);

[numthreads(1, 1, 1)]
[shader("compute")]
void CsObjectTransformTest(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gObjectTransformTest.count)
    {
        return;
    }
    ByteAddressBuffer cases = (DescriptorHandle<ByteAddressBuffer>)gObjectTransformTest.casesSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gObjectTransformTest.resultUav;
    const uint base = id.x * 64u;
    // 行列の詰め方(行優先 / 列優先)に依らないよう、行を float4 で読んで組む。
    const float4 row0 = asfloat(cases.Load4(base + 0u));
    const float4 row1 = asfloat(cases.Load4(base + 16u));
    const float4 row2 = asfloat(cases.Load4(base + 32u));
    const float3 p = asfloat(cases.Load4(base + 48u)).xyz;
    const float3x4 localToWorld = float3x4(row0, row1, row2);

    // [0] ワールドの点 → オブジェクト / [16] ワールドの方向 → オブジェクト / [32] [0] をワールドへ戻したもの。
    const float3 objectPosition = WorldToObjectPosition(localToWorld, p);
    const float3 objectVector = WorldToObjectVector(localToWorld, p);
    const float3 roundTrip = ObjectToWorldPosition(localToWorld, objectPosition);
    const uint outBase = id.x * 48u;
    results.Store4(outBase + 0u, asuint(float4(objectPosition, 0.0)));
    results.Store4(outBase + 16u, asuint(float4(objectVector, 0.0)));
    results.Store4(outBase + 32u, asuint(float4(roundTrip, 0.0)));
}
