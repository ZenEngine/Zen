// 選択アウトライン(選択中オブジェクトの縁取り)。2 パス構成:
//   1. VsSelectionMask/PsSelectionMask : 選択中インスタンスだけを R8_Unorm マスクへ描く(深度なし=
//      遮蔽越しでも全シルエット。複数選択はマスクの合併になり、選択集合の境界だけが縁取られる)。
//   2. VsSelectionOutline/PsSelectionOutline : マスクのスクリーンスペース エッジ検出で LDR へ縁取りを合成。
// エッジ検出はジオメトリ非依存(マスクさえ書ければよい)ので、将来メッシュレット化しても
// 「選択インスタンスをマスクへ描く」パスを差し替えるだけで互換。
// VisBuffer 由来のマスク生成(GPU 生成の植生)は SelectionMaskVisBuffer.slang にある。パス定数の
// スロットは b2 の 1 本しかないので、**1 ファイルに 1 パス**に分けてある(同居すると b2 が重複する)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Core.FullscreenTriangle;

// push 定数(b0)。マスク描画用(MeshFeature::CollectSelectionMaskPackets が充填)。
cbuffer MaskPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex; // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gPad0;
    uint gPad1;
};

struct MaskVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
MaskVsOut VsSelectionMask(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 量子化 16B ストライド(デコードは LoadMeshVertex)
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    MaskVsOut output;
    output.position = mul(gViewParams.viewProj, mul(gModel, float4(localPosition, 1.0)));
    return output;
}

[shader("pixel")]
float PsSelectionMask(MaskVsOut input) : SV_Target0
{
    return 1.0;
}

// ---- 合成(フルスクリーン)。マスクの外側 thicknessPx ピクセルを縁取り色で塗る。 ----

struct OutlinePassConstants
{
    uint maskIndex;    // 選択マスク(R8_Unorm)の SRV
    uint thicknessPx;  // 縁取りの太さ(px。1〜3 想定)
    uint screenWidth;
    uint screenHeight;
    float4 color;      // 縁取り色(straight alpha。プリマルチはシェーダで行う)
};
ConstantBuffer<OutlinePassConstants> gOutlineConstants : register(b2);

[shader("vertex")]
FullscreenVsOut VsSelectionOutline(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsSelectionOutline(FullscreenVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float>> maskHandle = (DescriptorHandle<Texture2D<float>>)gOutlineConstants.maskIndex;
    Texture2D<float> mask = maskHandle;

    const int2 pixel = int2(input.position.xy);
    const int2 maxPixel = int2(int(gOutlineConstants.screenWidth) - 1, int(gOutlineConstants.screenHeight) - 1);

    // マスク内部は塗らない(縁取りは外側)。
    if (mask.Load(int3(pixel, 0)) > 0.5)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // 半径 thicknessPx の 8 方向リングにマスクがあれば縁。ループ上限は静的 3(unroll 可能)にし、
    // 実際の太さは動的 continue で間引く(1〜3px)。
    const int radius = clamp(int(gOutlineConstants.thicknessPx), 1, 3);
    float neighbor = 0.0;
    [unroll]
    for (int r = 1; r <= 3; ++r)
    {
        if (r > radius)
        {
            continue;
        }
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(r, 0), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(-r, 0), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(0, r), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(0, -r), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(r, r), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(r, -r), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(-r, r), int2(0, 0), maxPixel), 0)));
        neighbor = max(neighbor, mask.Load(int3(clamp(pixel + int2(-r, -r), int2(0, 0), maxPixel), 0)));
    }

    if (neighbor <= 0.5)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    // プリマルチプライド アルファ(合成 PSO は One / InvSrcAlpha)。
    const float alpha = gOutlineConstants.color.a;
    return float4(gOutlineConstants.color.rgb * alpha, alpha);
}
