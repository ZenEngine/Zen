// テスト専用(RendererTests SamplerFeedbackMip)。明示勾配の標本ごとに WriteSamplerFeedbackGrad で「そのサンプルが触れる最も細かい
// mip」をフィードバックマップへ書く(サンプル自体はしない)。GPU のテクスチャユニットが実際に選ぶ mip を、Zen 側の mip の式
// (ストリーミングの見積もり・常駐 mip のクランプ)と突き合わせる。参照されない限り PSO 化されない。D3D12(Sampler Feedback
// Tier 0.9 以上)専用。
import ZnShaders.Scene.ZenMaterial; // gLinearClamp / gAnisoClamp(静的サンプラの正典)

struct SamplerFeedbackTestConstants
{
    uint textureSrv;  // 対のテクスチャ(Texture2D)
    uint feedbackUav; // FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP>
    uint casesSrv;    // ByteAddressBuffer: 標本 32B × count = float2 uv / float2 ddx / float2 ddy / float clamp / uint aniso
    uint count;
    uint resultUav;   // CsSampleGradClampTest: RWByteAddressBuffer(float × count)
    uint packedTextureRef; // CsSampleGradClampTest: マテリアルのパック済みテクスチャ参照(SRV 下位 24bit + サンプラ上位 8bit)
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<SamplerFeedbackTestConstants> gSamplerFeedbackTest : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsSamplerFeedbackTestWrite(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gSamplerFeedbackTest.count)
    {
        return;
    }
    ByteAddressBuffer cases = (DescriptorHandle<ByteAddressBuffer>)gSamplerFeedbackTest.casesSrv;
    const float4 a = asfloat(cases.Load4(dtid.x * 32u + 0u));
    const uint4 b = cases.Load4(dtid.x * 32u + 16u);
    const float2 uv = a.xy;
    const float2 uvDdx = a.zw;
    const float2 uvDdy = asfloat(b.xy);
    const float clampLod = asfloat(b.z);
    Texture2D<float4> texture = (DescriptorHandle<Texture2D<float4>>)gSamplerFeedbackTest.textureSrv;
    FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> feedback =
        (DescriptorHandle<FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP>>)gSamplerFeedbackTest.feedbackUav;
    if (b.w != 0u)
    {
        feedback.WriteSamplerFeedbackGrad(texture, gAnisoClamp, uv, uvDdx, uvDdy, clampLod);
    }
    else
    {
        feedback.WriteSamplerFeedbackGrad(texture, gLinearClamp, uv, uvDdx, uvDdy, clampLod);
    }
}

// 実際のサンプルが使う LOD を読む。**本番のマテリアルのヘルパー**(ZenMaterial.sampleBindless2DGrad = SampleGrad +
// 常駐下限 mip 表のクランプ)をそのまま呼ぶ。テクスチャは mip k の全テクセルが k = 3 線形フィルタで返る値 = 使った LOD(クランプ後)
// そのもの。フィードバックはクランプを記録しない GPU がある(RendererTests SamplerFeedbackMip の注記)ので、常駐 mip のクランプは
// こちらで確かめる(クランプ値は常駐下限 mip 表 = bindless 固定番号 0 の表から来る)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsSampleGradClampTest(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gSamplerFeedbackTest.count)
    {
        return;
    }
    ByteAddressBuffer cases = (DescriptorHandle<ByteAddressBuffer>)gSamplerFeedbackTest.casesSrv;
    const float4 a = asfloat(cases.Load4(dtid.x * 32u + 0u));
    const uint4 b = cases.Load4(dtid.x * 32u + 16u);
    const float lod = sampleBindless2DGrad(gSamplerFeedbackTest.packedTextureRef, a.xy, a.zw, asfloat(b.xy)).x;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gSamplerFeedbackTest.resultUav;
    results.Store(dtid.x * 4u, asuint(lod));
}
