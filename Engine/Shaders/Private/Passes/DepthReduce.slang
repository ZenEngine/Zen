// SDSM 用の深度 min/max リダクション。シーン深度(reverse-Z。0=空=ジオメトリ無し)を全画素走査し、
// 可視深度の [min, max] を 2 uint の raw バッファへ求める。非負 float は asuint が単調なので
// ビットパターンのまま InterlockedMin/Max できる。結果は CPU が readback し(フレーム遅延)、
// カスケード分割を実際の可視レンジへタイトフィットする(ShadowRenderer)。
struct DepthReduceConstants
{
    uint depthTextureIndex; // シーン深度(R32_Float, reverse-Z)の SRV
    uint outputUavIndex;    // 結果バッファ UAV([0]=minBits, [4]=maxBits)
    uint width;             // 深度バッファの寸法
    uint height;
};
ConstantBuffer<DepthReduceConstants> gDepthReduce : register(b2);

static const uint kFloatMaxBits = 0x7F7FFFFF; // FLT_MAX(min の初期値)

// 結果バッファの初期化(1 スレッド)。リダクション本体の前に毎フレーム走る。
// 注意: [numthreads] は [shader(...)] の**前**に書く(ビルドの発見正規表現が間の属性を許さない)。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsDepthReduceInit()
{
    DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)gDepthReduce.outputUavIndex;
    RWByteAddressBuffer output = handle;
    output.Store(0, kFloatMaxBits); // min(depth)
    output.Store(4, 0);             // max(depth)
}

groupshared uint gsMinBits;
groupshared uint gsMaxBits;

// 16×16 グループ内で groupshared に縮約 → グループごとに 2 回だけグローバル atomic。
[numthreads(16, 16, 1)]
[shader("compute")]
void CsDepthReduce(uint3 dispatchThreadId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex == 0)
    {
        gsMinBits = kFloatMaxBits;
        gsMaxBits = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    if (dispatchThreadId.x < gDepthReduce.width && dispatchThreadId.y < gDepthReduce.height)
    {
        DescriptorHandle<Texture2D<float>> depthHandle = (DescriptorHandle<Texture2D<float>>)gDepthReduce.depthTextureIndex;
        Texture2D<float> depthTex = depthHandle;
        const float depth = depthTex.Load(int3(dispatchThreadId.xy, 0));
        if (depth > 0.0) // reverse-Z: 0 = 空(ジオメトリ無し)は除外
        {
            InterlockedMin(gsMinBits, asuint(depth));
            InterlockedMax(gsMaxBits, asuint(depth));
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0)
    {
        DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)gDepthReduce.outputUavIndex;
        RWByteAddressBuffer output = handle;
        output.InterlockedMin(0, gsMinBits);
        output.InterlockedMax(4, gsMaxBits);
    }
}
