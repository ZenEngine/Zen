// 分離半透明の合成(Docs/Design/TranslucencyPass.md §10)。
// DOF / モーションブラーの後に、別の層へ描いた半透明(rgb = premultiplied の色、a = 層の透過率。クリア (0,0,0,1))を
// scene.rgb × layer.a + layer.rgb で重ねる。層は unjittered で描かれているので TAA 後の画像とずれない。
// scene の alpha は素通し(トーンマップ側の既存契約を壊さない)。

struct SeparateTranslucencyCompositeConstants
{
    uint sceneSrv;  // DOF / MB 後の HDR
    uint layerSrv;  // 分離半透明の層(SceneColorHdr と同じ形式)
    uint targetUav; // 出力(RGBA16F・新しいテクスチャ)
    uint _pad0;

    uint2 size;     // 出力解像度(8 の倍数でないサイズの範囲外スレッドを早期 return)
    uint2 _pad1;
};
ConstantBuffer<SeparateTranslucencyCompositeConstants> gSeparateTranslucencyComposite : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSeparateTranslucencyComposite(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (any(dispatchThreadId.xy >= gSeparateTranslucencyComposite.size))
    {
        return;
    }
    Texture2D<float4> scene = (DescriptorHandle<Texture2D<float4>>)gSeparateTranslucencyComposite.sceneSrv;
    Texture2D<float4> layer = (DescriptorHandle<Texture2D<float4>>)gSeparateTranslucencyComposite.layerSrv;
    RWTexture2D<float4> target = (DescriptorHandle<RWTexture2D<float4>>)gSeparateTranslucencyComposite.targetUav;

    const int3 pixel = int3(dispatchThreadId.xy, 0);
    const float4 sceneColor = scene.Load(pixel);
    const float4 layerColor = layer.Load(pixel);
    target[dispatchThreadId.xy] = float4(sceneColor.rgb * layerColor.a + layerColor.rgb, sceneColor.a);
}
