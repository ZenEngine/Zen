// 幾何スペキュラ AA(ZnShaders.Shading.SpecularAa)とクリアコートへの適用(ZnShaders.Shading.ClearCoat)の検証用コンピュート。
// 出荷しているモジュールをそのまま import して呼ぶ(式を書き写さない)。1 スレッド = 1 ケース。
//
// ケース i の入力: 粗さ r = 0.02 + 0.1 * (i % 8)、法線の微分 = (0.04 * (i / 8), 0, 0) と (0, 0.02 * (i / 8), 0)。
// 出力(ケースごとに 6 float):
//   0: FilterRoughnessGeometric(r)                          … 下地の粗さ
//   1: FilterClearCoatGeometric(float2(0.7, r)).y           … コートの粗さ
//   2: FilterClearCoatGeometric(float2(0.7, r)).x           … コートの量(変わらないこと)
//   3: EncodeGBufferRoughnessMetallic(.., coat).a           … G-Buffer に載るコートの粗さ
//   4: EncodeGBufferRoughnessMetallic(.., 非コート).b + .a  … 非コート(x < 0)は 0 のまま
//   5: 入力の r

import ZnShaders.Shading.SpecularAa;
import ZnShaders.Shading.ClearCoat;

cbuffer Push : register(b0)
{
    uint uavIndex;  // 出力 RWByteAddressBuffer(float × 6 × caseCount)
    uint caseCount;
    float strength; // r.SpecularAA.Strength 相当
    uint pad0;
};

static const uint kOutputsPerCase = 6;

[numthreads(64, 1, 1)]
[shader("compute")]
void CsSpecularAa(uint3 threadId : SV_DispatchThreadID)
{
    const uint i = threadId.x;
    if (i >= caseCount)
    {
        return;
    }
    const float roughness = 0.02 + 0.1 * float(i % 8);
    const float variation = float(i / 8);
    const float3 normalDdx = float3(0.04 * variation, 0.0, 0.0);
    const float3 normalDdy = float3(0.0, 0.02 * variation, 0.0);

    const float baseFiltered = FilterRoughnessGeometric(roughness, normalDdx, normalDdy, strength);
    const float2 coat = FilterClearCoatGeometric(float2(0.7, roughness), normalDdx, normalDdy, strength);
    const float4 coatEncoded = EncodeGBufferRoughnessMetallic(baseFiltered, 0.0, coat);
    const float2 nonCoat = FilterClearCoatGeometric(float2(-1.0, roughness), normalDdx, normalDdy, strength);
    const float4 nonCoatEncoded = EncodeGBufferRoughnessMetallic(baseFiltered, 0.0, nonCoat);

    DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
    RWByteAddressBuffer output = handle;
    const uint base = i * kOutputsPerCase * 4;
    output.Store(base + 0, asuint(baseFiltered));
    output.Store(base + 4, asuint(coat.y));
    output.Store(base + 8, asuint(coat.x));
    output.Store(base + 12, asuint(coatEncoded.a));
    output.Store(base + 16, asuint(nonCoatEncoded.b + nonCoatEncoded.a));
    output.Store(base + 20, asuint(roughness));
}
