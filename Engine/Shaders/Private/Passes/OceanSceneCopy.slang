// **海洋 forward 用の不透明シーンコピー CS**(M2)。スカイ/雲の後・Translucent の前に
// SceneColorHdr と SceneDepth を永続テクスチャへコピーする(屈折の背景 + 水厚の算出元)。
// 永続化する理由: 半透明 packet の定数はグラフ実行前に確定するため、transient の SRV index を
// 渡せない(永続 = SRV が安定 = OceanParams ヘッダに載る)。
struct OceanSceneCopyConstants
{
    uint colorSrv;   // SceneColorHdr(RGBA16F)
    uint depthSrv;   // SceneDepth(R32F、reverse-Z)
    uint colorUav;   // コピー先(RGBA16F)
    uint depthUav;   // コピー先(R32F)
    uint width;
    uint height;
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<OceanSceneCopyConstants> gOceanSceneCopy : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanSceneCopy(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gOceanSceneCopy.width || dtid.y >= gOceanSceneCopy.height)
    {
        return;
    }
    Texture2D<float4> color = (DescriptorHandle<Texture2D<float4>>)gOceanSceneCopy.colorSrv;
    Texture2D<float> depth = (DescriptorHandle<Texture2D<float>>)gOceanSceneCopy.depthSrv;
    RWTexture2D<float4> colorDst = (DescriptorHandle<RWTexture2D<float4>>)gOceanSceneCopy.colorUav;
    RWTexture2D<float> depthDst = (DescriptorHandle<RWTexture2D<float>>)gOceanSceneCopy.depthUav;
    colorDst[dtid.xy] = color.Load(int3(dtid.xy, 0));
    depthDst[dtid.xy] = depth.Load(int3(dtid.xy, 0));
}
