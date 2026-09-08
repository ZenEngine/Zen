// メッシュレット経路の velocity パス(TAA 用)。**レガシー MeshVelocity は depth EQUAL 前提**
// (「G-Buffer と同一の頂点変換」)だが、メッシュレット経路の深度は DAG cut 済みジオメトリ+
// メッシュシェーダの変換式で書かれるため EQUAL が成立しない(picking と同じ崩れ方)。
// このパスは**可視リストの同じクラスタを同じ MS 変換式で再ラスタ**するので、深度がビット一致し
// EQUAL が通る。動いたインスタンス(kMeshletInstanceFlagMoved)だけを出力し、静的ピクセル
// (velocity=0)は TAA resolve のカメラ再投影がカバーする(レガシーと同じ契約)。
// velocity の量・ジッタ規約は MeshVelocity.slang と同一(unjitter 済み NDC 差分 → UV 空間)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.MeshVertex;

// パス定数(b2)。行列は b1(gViewParams = SetViewConstants)から取る(レガシー velocity と同一)。
struct MeshletVelocityConstants
{
    uint visibleListSrv;  // raw: uint2 {instanceIndex, meshletIndex}(詰め後の密リスト)
    uint instancesSrv;    // MeshletInstanceGpu 配列(128B)
    uint prevInstancesSrv; // 前フレーム transform 配列(80B。occlusion カリングと共用)
    uint visibleMeshletCapacity;

    uint countersSrv;          // byte8 = 相1の生存クラスタ数(相2 追記の slotBase 用)
    uint slotBaseFromCounters; // 1 = slot に counters[byte8] を足す(二相の復活分 [n1,n1+n2) を描く)
    uint windSrv;              // 植生の風(FoliageWindGpu raw SRV。0xFFFFFFFF = 無し)。prev は prevTime で評価
    uint _pad1;
};
ConstantBuffer<MeshletVelocityConstants> gMeshletVelocity : register(b2);

struct MeshletVelocityVertex
{
    float4 position : SV_Position;
    float4 curClip : TEXCOORD0;  // ジッタ除去済みの現クリップ座標
    float4 prevClip : TEXCOORD1; // 前フレームのクリップ座標(prevViewProj は unjittered)
};

// 1 グループ = 1 スロット(VisBufferRaster と同じ構成)。動いていないインスタンスのクラスタは 0 出力。
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
[shader("mesh")]
void MsMeshletVelocity(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    OutputVertices<MeshletVelocityVertex, kMeshletMaxVertices> outVertices,
    OutputIndices<uint3, kMeshletMaxTriangles> outTriangles)
{
    uint slotBase = 0;
    if (gMeshletVelocity.slotBaseFromCounters != 0)
    {
        ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletVelocity.countersSrv;
        slotBase = counters.Load(8);
    }
    const uint slot = slotBase + FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    const bool overflow = (slot >= gMeshletVelocity.visibleMeshletCapacity);

    const uint2 visible = LoadVisibleListEntry(gMeshletVelocity.visibleListSrv, overflow ? 0 : slot);
    bool empty = overflow || (visible.y == kEmptyMeshlet);

    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gMeshletVelocity.instancesSrv, empty ? 0 : visible.x);
    // 動いたインスタンスだけ(静的 = velocity 0 = クリア値のまま。カメラ再投影がカバーする)。
    empty = empty || (instance.flags & kMeshletInstanceFlagMoved) == 0;

    ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)instance.meshletBufferSrv;
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);
    const uint vertexCount = empty ? 0 : MeshletVertexCount(header);
    const uint triangleCount = empty ? 0 : MeshletTriangleCount(header);
    SetMeshOutputCounts(vertexCount, triangleCount);

    if (thread < vertexCount)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, thread);
        ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)instance.vertexBufferSrv;
        const float3 rawPositionLocal = LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes);
        const float3 positionLocal = ApplyFoliageWind(instance, vertices, globalVertex, rawPositionLocal,
            gMeshletVelocity.windSrv, true);
        const float3 positionWorld = TransformPoint(instance, positionLocal);
        const MeshletPrevTransform prevXf = LoadMeshletPrevTransform(gMeshletVelocity.prevInstancesSrv, visible.x);
        // スキンは前フレームの**スキン済み頂点バッファ**から prev 位置を読む(ヘッダ=格子は cur と
        // 同一なので同じデコードでよい)。0 = 非スキン(従来: cur 頂点 × prev 行列)。
        // 植生の風は前フレーム時刻で同じ式を評価する(風の動きが velocity に出る = TAA が正しく追従)。
        float3 prevPositionLocal = ApplyFoliageWind(instance, vertices, globalVertex, rawPositionLocal,
            gMeshletVelocity.windSrv, false);
        if (prevXf.prevVertexBufferSrv != 0)
        {
            ByteAddressBuffer prevVertices = (DescriptorHandle<ByteAddressBuffer>)prevXf.prevVertexBufferSrv;
            prevPositionLocal = LoadMeshVertexPosition(prevVertices, globalVertex * kMeshVertexStrideBytes);
        }
        const float3 prevPositionWorld = TransformPointPrev(prevXf, prevPositionLocal);

        MeshletVelocityVertex vertex;
        // ラスタライズはジッタ入り(VisBufferRaster と同じ式 = 深度がビット一致し EQUAL が通る)。
        vertex.position = mul(gViewParams.viewProj, float4(positionWorld, 1.0));
        vertex.curClip = vertex.position;
        vertex.curClip.xy -= gViewParams.jitter * vertex.curClip.w; // unjitter(MeshVelocity と同一規約)
        vertex.prevClip = mul(gViewParams.prevViewProj, float4(prevPositionWorld, 1.0));
        outVertices[thread] = vertex;
    }

    if (thread < triangleCount)
    {
        // CullMode::None(レガシー velocity と同じ)なので巻き順の補正は不要。
        outTriangles[thread] = LoadMeshletTriangle(
            meshletData, instance.trianglesOffsetBytes, header, thread, false);
    }
}

[shader("pixel")]
float2 PsMeshletVelocity(MeshletVelocityVertex input) : SV_Target0
{
    // 前フレームでカメラ背面(w<=0)は棄却保証の画面外センチネル(理由は MeshVelocity.slang と同一)。
    if (input.prevClip.w <= 1e-6)
    {
        return float2(2.0, 2.0);
    }
    const float2 curNdc = input.curClip.xy / input.curClip.w;
    const float2 prevNdc = input.prevClip.xy / input.prevClip.w;
    // UV 空間の移動量(prevUv = uv - velocity で引けるよう cur - prev)。MeshVelocity.slang と同一。
    return (curNdc - prevNdc) * float2(0.5, -0.5);
}
