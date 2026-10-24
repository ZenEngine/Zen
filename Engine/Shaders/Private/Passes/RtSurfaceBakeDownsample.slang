// レイトレのヒット面の焼き(Docs/Design/RtSurfaceBake.md)の mip を 1 段作る。A / B / C の 3 枚を同じ dispatch で縮める。
// 2×2 の単純平均。A はリニアのベースカラー + 不透明度(Masked は 0/1 の平均 = 被覆率)なので、どれも平均してよい。
struct RtSurfaceBakeDownsampleConstants
{
    uint baseSrv;          // Texture2D<float4>(A の 1 段上の mip だけのビュー)
    uint emissiveSrv;      // B
    uint roughMetalSrv;    // C
    uint baseUav;          // RWTexture2D<float4>(A のこの mip)

    uint emissiveUav;
    uint roughMetalUav;
    uint size;             // この mip の一辺(テクセル)
    uint pad0;
};
ConstantBuffer<RtSurfaceBakeDownsampleConstants> gDownsample : register(b2);

float4 Average2x2(Texture2D<float4> source, uint2 dst)
{
    const int2 src = int2(dst * 2u);
    return 0.25 * (source.Load(int3(src, 0)) + source.Load(int3(src + int2(1, 0), 0))
        + source.Load(int3(src + int2(0, 1), 0)) + source.Load(int3(src + int2(1, 1), 0)));
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsRtSurfaceBakeDownsample(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 p = dispatchThreadId.xy;
    if (p.x >= gDownsample.size || p.y >= gDownsample.size)
    {
        return;
    }
    Texture2D<float4> baseSource = (DescriptorHandle<Texture2D<float4>>)gDownsample.baseSrv;
    Texture2D<float4> emissiveSource = (DescriptorHandle<Texture2D<float4>>)gDownsample.emissiveSrv;
    Texture2D<float4> roughMetalSource = (DescriptorHandle<Texture2D<float4>>)gDownsample.roughMetalSrv;
    RWTexture2D<float4> baseTarget = (DescriptorHandle<RWTexture2D<float4>>)gDownsample.baseUav;
    RWTexture2D<float4> emissiveTarget = (DescriptorHandle<RWTexture2D<float4>>)gDownsample.emissiveUav;
    RWTexture2D<float4> roughMetalTarget = (DescriptorHandle<RWTexture2D<float4>>)gDownsample.roughMetalUav;
    baseTarget[p] = Average2x2(baseSource, p);
    emissiveTarget[p] = Average2x2(emissiveSource, p);
    roughMetalTarget[p] = Average2x2(roughMetalSource, p);
}
