// 選択アウトライン(選択中オブジェクトの縁取り)。2 パス構成:
//   1. VsSelectionMask/PsSelectionMask : 選択中インスタンスだけを R8_Unorm マスクへ描く(深度なし=
//      遮蔽越しでも全シルエット。複数選択はマスクの合併になり、選択集合の境界だけが縁取られる)。
//   2. VsSelectionOutline/PsSelectionOutline : マスクのスクリーンスペース エッジ検出で LDR へ縁取りを合成。
// エッジ検出はジオメトリ非依存(マスクさえ書ければよい)ので、将来メッシュレット化しても
// 「選択インスタンスをマスクへ描く」パスを差し替えるだけで互換。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Scene.MeshletGpuScene; // VisBuffer payload → instance → pickingId(GPU 生成の植生の選択)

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
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 32B ストライド(pos3 + normal3 + uv2)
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


// ---- VisBuffer 由来のマスク(GPU 生成の植生 = CPU 側に描画 packet が無いインスタンス。Foliage.md M7)----
// 画素の payload → slot → 可視リスト → インスタンス → pickingId が選択集合に入っていればマスクを 1 にする。
// マスクは出力解像度、VisBuffer は描画解像度なので座標を比例で写す。
struct SelectionVisMaskConstants
{
    uint visBufferSrv;   // Texture2D<uint>
    uint visibleListSrv; // raw: uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;   // MeshletInstanceGpu 配列
    uint maskUav;        // RWTexture2D<float>(R8_Unorm)

    uint maskWidth;
    uint maskHeight;
    uint visWidth;
    uint visHeight;

    uint selectedCount;  // <= 16
    uint _pad0;
    uint _pad1;
    uint _pad2;
    uint4 selectedIds[4]; // 選択された pickingId(16 個まで)
};
ConstantBuffer<SelectionVisMaskConstants> gSelectionVis : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSelectionMaskFromVisBuffer(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= gSelectionVis.maskWidth || pixel.y >= gSelectionVis.maskHeight)
    {
        return;
    }
    const uint2 visPixel = uint2(
        min((pixel.x * gSelectionVis.visWidth) / max(gSelectionVis.maskWidth, 1u), gSelectionVis.visWidth - 1),
        min((pixel.y * gSelectionVis.visHeight) / max(gSelectionVis.maskHeight, 1u), gSelectionVis.visHeight - 1));
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gSelectionVis.visBufferSrv;
    const uint payload = visBuffer.Load(int3(visPixel, 0));
    if (payload == 0)
    {
        return;
    }
    const uint slot = (payload - 1) >> 7;
    const uint2 visible = LoadVisibleListEntry(gSelectionVis.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return;
    }
    const MeshletInstanceRecord instance = LoadMeshletInstance(gSelectionVis.instancesSrv, visible.x);
    const uint pickingId = instance.pickingId;
    if (pickingId == 0)
    {
        return;
    }
    bool selected = false;
    [unroll]
    for (uint i = 0; i < 16; ++i)
    {
        const uint id = gSelectionVis.selectedIds[i / 4][i % 4];
        selected = selected || (i < gSelectionVis.selectedCount && id == pickingId);
    }
    if (!selected)
    {
        return;
    }
    RWTexture2D<float> mask = (DescriptorHandle<RWTexture2D<float>>)gSelectionVis.maskUav;
    mask[pixel] = 1.0;
}
