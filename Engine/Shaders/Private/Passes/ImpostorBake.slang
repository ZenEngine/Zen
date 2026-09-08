// 八面体インポスタの焼き込み(Foliage.md M6): 1 視線方向ぶんの GBuffer タイル(VisBuffer リゾルブの出力)を
// アトラスのセルへ写す。albedo.a = 被覆(VisBuffer payload != 0)。法線は G-Buffer の oct(ワールド = 木ローカル。
// 焼きは恒等変換で行う)をそのまま。
struct ImpostorBakeCopyConstants
{
    uint baseColorSrv;  // Texture2D<float4>(リゾルブ G-Buffer 0)
    uint normalSrv;     // Texture2D<float4>(G-Buffer 1 = oct 法線 RG)
    uint visBufferSrv;  // Texture2D<uint>(payload。0 = 無効)
    uint albedoUav;     // RWTexture2D<float4>(アトラス RGBA8)

    uint normalUav;     // RWTexture2D<float4>(アトラス RG16F)
    uint tileX;         // セルの左上(画素)
    uint tileY;
    uint tileSize;
};
ConstantBuffer<ImpostorBakeCopyConstants> gBakeCopy : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsImpostorBakeCopy(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 p = dispatchThreadId.xy;
    if (p.x >= gBakeCopy.tileSize || p.y >= gBakeCopy.tileSize)
    {
        return;
    }
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gBakeCopy.visBufferSrv;
    Texture2D<float4> baseColor = (DescriptorHandle<Texture2D<float4>>)gBakeCopy.baseColorSrv;
    Texture2D<float4> normal = (DescriptorHandle<Texture2D<float4>>)gBakeCopy.normalSrv;
    RWTexture2D<float4> albedoAtlas = (DescriptorHandle<RWTexture2D<float4>>)gBakeCopy.albedoUav;
    RWTexture2D<float4> normalAtlas = (DescriptorHandle<RWTexture2D<float4>>)gBakeCopy.normalUav;

    const bool covered = visBuffer.Load(int3(p, 0)) != 0;
    const float3 color = covered ? baseColor.Load(int3(p, 0)).rgb : float3(0.0, 0.0, 0.0);
    const float2 oct = covered ? normal.Load(int3(p, 0)).xy : float2(0.5, 0.5);
    const uint2 dst = uint2(gBakeCopy.tileX, gBakeCopy.tileY) + p;
    albedoAtlas[dst] = float4(color, covered ? 1.0 : 0.0);
    normalAtlas[dst] = float4(oct, 0.0, 0.0);
}
