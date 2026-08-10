// Bloom(Jimenez 2014 "Next Generation Post Processing in Call of Duty: Advanced Warfare" 系)。
// D3D12_Research(MIT, Simon Coenen)の Bloom.hlsl を Slang へ移植。
//  - ダウンサンプル: 13 タップ(部分平均 4 点 ×5 組の重み付き)。初段のみ Karis average で火の粉を抑制
//  - アップサンプル: 3×3 テントで 1 段下の結果を持ち上げ、lerp(current, tent, radius) で蓄積
//  - 合成: しきい値なしの低強度 lerp(scene, bloom, strength)(エネルギー自然なモダン形)
// ピラミッドはミップ毎に独立テクスチャ(RenderGraph の whole-resource 追跡と整合させるため)。
struct BloomPassConstants
{
    uint sourceIndex;    // down: 前段(初段は scene)/ up: 現段の down / composite: scene
    uint sourceBIndex;   // up: 1 段下のアップ結果 / composite: bloom 最上段(他は未使用)
    uint targetUavIndex; // 出力(RGBA16F)
    uint karisAverage;   // down 初段のみ 1(輝度逆数重みで火の粉を潰す)

    float2 targetInvSize; // 1/出力解像度
    float radiusStrength; // up: radius(オクターブ減衰)/ composite: strength
    float pad0;
    uint2 targetSize;     // 出力解像度(8 の倍数でないサイズの範囲外スレッドを早期 return)
    uint2 pad12;
};
ConstantBuffer<BloomPassConstants> gBloom : register(b2);

// GlobalRootSignature の静的サンプラ(s0=PointClamp / s2=LinearClamp)。
SamplerState gBloomPointClamp : register(s0);
SamplerState gBloomLinearClamp : register(s2);

float GetLuminance(float3 color)
{
    // リニア Rec.709 の測光輝度(Core.Color の Luminance と同係数)。移植元の 0.299/0.587/0.114 は
    // ガンマ空間 Rec.601 luma で、リニア HDR の Karis 重みに使うと青ハイライトを過大に抑制する。
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float3 ComputePartialAverage(float3 v0, float3 v1, float3 v2, float3 v3)
{
    if (gBloom.karisAverage != 0)
    {
        const float w0 = 1.0 / (1.0 + GetLuminance(v0));
        const float w1 = 1.0 / (1.0 + GetLuminance(v1));
        const float w2 = 1.0 / (1.0 + GetLuminance(v2));
        const float w3 = 1.0 / (1.0 + GetLuminance(v3));
        return (v0 * w0 + v1 * w1 + v2 * w2 + v3 * w3) / (w0 + w1 + w2 + w3);
    }
    return 0.25 * (v0 + v1 + v2 + v3);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsBloomDownsample(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (any(dispatchThreadId.xy >= gBloom.targetSize)) { return; } // 範囲外スレッド(非8倍数解像度)
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) * gBloom.targetInvSize;
    DescriptorHandle<Texture2D<float4>> sourceHandle = (DescriptorHandle<Texture2D<float4>>)gBloom.sourceIndex;
    Texture2D<float4> source = sourceHandle;
    DescriptorHandle<RWTexture2D<float4>> targetHandle = (DescriptorHandle<RWTexture2D<float4>>)gBloom.targetUavIndex;
    RWTexture2D<float4> target = targetHandle;

    // 13 タップ(offset はソーステクセル単位。ソースは出力の 2 倍解像度)。
    const float3 m0 = source.SampleLevel(gBloomLinearClamp, uv, 0, int2(-1,  1)).xyz;
    const float3 m1 = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 1,  1)).xyz;
    const float3 m2 = source.SampleLevel(gBloomLinearClamp, uv, 0, int2(-1, -1)).xyz;
    const float3 m3 = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 1, -1)).xyz;

    const float3 tl = source.SampleLevel(gBloomLinearClamp, uv, 0, int2(-2,  2)).xyz;
    const float3 t  = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 0,  2)).xyz;
    const float3 tr = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 2,  2)).xyz;
    const float3 l  = source.SampleLevel(gBloomLinearClamp, uv, 0, int2(-2,  0)).xyz;
    const float3 c  = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 0,  0)).xyz;
    const float3 r  = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 2,  0)).xyz;
    const float3 bl = source.SampleLevel(gBloomLinearClamp, uv, 0, int2(-2, -2)).xyz;
    const float3 b  = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 0, -2)).xyz;
    const float3 br = source.SampleLevel(gBloomLinearClamp, uv, 0, int2( 2, -2)).xyz;

    float3 outColor = ComputePartialAverage(m0, m1, m2, m3) * 0.5;
    outColor += ComputePartialAverage(tl, t, c, l) * 0.125;
    outColor += ComputePartialAverage(tr, t, c, r) * 0.125;
    outColor += ComputePartialAverage(bl, b, c, l) * 0.125;
    outColor += ComputePartialAverage(br, b, c, r) * 0.125;

    target[dispatchThreadId.xy] = float4(outColor, 1.0);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsBloomUpsample(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (any(dispatchThreadId.xy >= gBloom.targetSize)) { return; } // 範囲外スレッド(非8倍数解像度)
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) * gBloom.targetInvSize;
    DescriptorHandle<Texture2D<float4>> currentHandle = (DescriptorHandle<Texture2D<float4>>)gBloom.sourceIndex;
    Texture2D<float4> current = currentHandle;
    DescriptorHandle<Texture2D<float4>> previousHandle = (DescriptorHandle<Texture2D<float4>>)gBloom.sourceBIndex;
    Texture2D<float4> previous = previousHandle; // 1 段下(半分解像度)のアップ結果
    DescriptorHandle<RWTexture2D<float4>> targetHandle = (DescriptorHandle<RWTexture2D<float4>>)gBloom.targetUavIndex;
    RWTexture2D<float4> target = targetHandle;

    const float3 currentColor = current.SampleLevel(gBloomPointClamp, uv, 0).xyz;

    // 3×3 テント(1-2-1 の分離重み。offset は previous のテクセル単位)。
    float3 outColor = 0.0;
    outColor += 0.0625 * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2(-1,  1)).xyz;
    outColor += 0.125  * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2( 0,  1)).xyz;
    outColor += 0.0625 * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2( 1,  1)).xyz;
    outColor += 0.125  * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2(-1,  0)).xyz;
    outColor += 0.25   * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2( 0,  0)).xyz;
    outColor += 0.125  * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2( 1,  0)).xyz;
    outColor += 0.0625 * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2(-1, -1)).xyz;
    outColor += 0.125  * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2( 0, -1)).xyz;
    outColor += 0.0625 * previous.SampleLevel(gBloomLinearClamp, uv, 0, int2( 1, -1)).xyz;

    target[dispatchThreadId.xy] = float4(lerp(currentColor, outColor, gBloom.radiusStrength), 1.0);
}

// 合成: scene(フル解像度)へ bloom 最上段(半解像度)を低強度で混ぜる。しきい値なし。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsBloomComposite(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (any(dispatchThreadId.xy >= gBloom.targetSize)) { return; } // 範囲外スレッド(非8倍数解像度)
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) * gBloom.targetInvSize;
    DescriptorHandle<Texture2D<float4>> sceneHandle = (DescriptorHandle<Texture2D<float4>>)gBloom.sourceIndex;
    Texture2D<float4> scene = sceneHandle;
    DescriptorHandle<Texture2D<float4>> bloomHandle = (DescriptorHandle<Texture2D<float4>>)gBloom.sourceBIndex;
    Texture2D<float4> bloom = bloomHandle;
    DescriptorHandle<RWTexture2D<float4>> targetHandle = (DescriptorHandle<RWTexture2D<float4>>)gBloom.targetUavIndex;
    RWTexture2D<float4> target = targetHandle;

    const float4 sceneColor = scene.SampleLevel(gBloomPointClamp, uv, 0);
    const float3 bloomColor = bloom.SampleLevel(gBloomLinearClamp, uv, 0).xyz;
    target[dispatchThreadId.xy] = float4(
        lerp(sceneColor.xyz, bloomColor, gBloom.radiusStrength), sceneColor.a); // α(luma 等)は素通し
}
