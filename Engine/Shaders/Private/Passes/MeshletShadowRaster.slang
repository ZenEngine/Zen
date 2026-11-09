// メッシュレットシャドウ深度ラスタ(HW メッシュシェーダ)。カリングが出した可視メッシュレットを
// ライト空間(**標準 Z**・CSM ortho / スポット・ポイント透視)で depth-only 描画する。VisBuffer ラスタと
// 同じ「1 グループ = 1 スロット・DispatchMeshIndirect 1 コマンド」だが、payload/ハイブリッド分類/
// slotBase は持たない(シャドウは深度だけ書ければよく、可視リストの中身は使い捨て)。
//
// - depth-only(CSM/スポット): PS 無し(パイプラインが PS を持たない)。
// - 距離マップ(ポイント 6 面): PsMeshletShadowDistance が正規化距離を R16F へ書く
//   (レガシー ShadowDistance.slang の PS と同じ量 = ライティング側の比較と互換)。
// - Masked(Docs/Design/MeshletShadowMasked.md): 共有 MS は Masked のスロットを飛ばし、深度の経路だけ
//   MsMeshletShadowRasterMasked + マスク評価 PS のバケット毎 dispatch が描く(距離マップの Masked は従来経路)。
//
// 出典: REAC 2025 Capcom スライド 51-66(シャドウのメッシュレット化。SW ラスタ+深度再投影の
// 二相オクルーダまで込みで 6.7ms→2.3ms)。Zen はまず HW MS の depth-only + ライト空間カリング
// (ortho LOD = シャドウテクセル基準)から入る(SW 32bit アトミック/二相オクルーダは後続)。

// データ契約(インスタンスレコード/メッシュレットヘッダ/可視リスト)は共有モジュールに一元化。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.FoliageImpostor; // kMeshletInstanceFlagImpostor(インポスタは影を落とさない)
import ZnShaders.Shading.VisBufferRasterMask; // Masked の varying(主ビューのマスク PS と同じ凍結契約)

// パス定数(b2)。C++ は生成ミラー(MeshletShadowRaster.MsMeshletShadowRaster.g.h)を充填する。
struct MeshletShadowRasterConstants
{
    float4x4 viewProj;    // world → ライト clip(標準 Z: near=0)

    float3 lightPosition; // 距離マップ(ポイント面)用。depth-only は未使用
    float invRange;       // 1 / 減衰半径(距離の正規化)

    uint visibleListSrv;  // raw: uint2 {instanceIndex, meshletIndex}(詰め後の密リスト)
    uint instancesSrv;    // MeshletInstanceGpu 配列(80B)
    uint visibleMeshletCapacity; // タイル化 dispatch の端数グループ判定
    uint countersSrv;     // カリングの counters(byte8 = 相1の生存クラスタ数)。相2 追記の slotBase 用

    uint slotBaseFromCounters; // 1 = slot に counters[byte8] を足す(相2 = 密リストの追記領域 [n1,n1+n2) を描く)
    // 真 SDSM(GPU フィット): viewProj を CPU 定数でなく GPU フィットバッファから読む(同フレームの
    // CsShadowCascadeFit が書く)。0xFFFFFFFF = 無効(従来の viewProj 定数)。
    uint cascadeFitSrv;
    uint cascadeFitOffsetBytes; // このカスケードのブロック先頭(cascade * 256。viewProj = 列 4 本 @ +0)
    uint windSrv;         // 植生の風(FoliageWindGpu raw SRV。0xFFFFFFFF = 無し)。影も同じ変位で描く

    // 片面/両面の振り分け(VisBufferRaster と同じ形)。片面スロット = cull Back の PSO(表面だけが影を落とす)、
    // 両面スロット = cull None の PSO の別 dispatch(twoSidedPass = 1)。
    uint slotsSrv;           // スロットテーブル(バケットの TwoSided 印)
    uint hasTwoSidedBuckets; // 0 = 両面無し(スロットを読まない)
    uint twoSidedPass;       // 1 = この dispatch は両面スロットだけを描く
    uint meshesSrv;          // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く

    // Masked(マスク評価 PS のバケット毎 dispatch)。hasMaskedBuckets = 0 ならスロットを読まない(Masked の無いシーンは追加コスト無し)。
    uint hasMaskedBuckets;   // 1 = 共有 MS は Masked のスロットを飛ばす
    uint maskedShadowBucket; // MsMeshletShadowRasterMasked: このバケットのビン(MeshletShadowBin.slang)を描く
    uint materialBufferSrv;  // マテリアルパラメータの共有バッファ(マスク PS が per-primitive 属性経由で読む)
    float timeSeconds;       // マスクの Time

    uint binnedListSrv;      // MeshletShadowBin.slang の振り分け先(可視リストの slot index。ビンの区画ごとに連続)
    uint binRangesSrv;       // uint2 {offset, count} × ビン数(ビン = バケット × 2 + ラスタの種類。0 = HW)
    // 共有 MS の起動元: 0xFFFFFFFF = 可視リスト全体(従来。Masked / 片面・両面はグループごとに判定して飛ばす)。
    // それ以外 = この不透明のビン(片面 or 両面。Docs/Design/ShadowOpaqueBins.md)の区画だけを起動する(判定はビンで済んでいる)。
    uint opaqueBin;
    uint maskedTailMips;     // 1 = Masked の切り抜きを mip tail でクランプする(r.Shadow.Masked.TailMips。ShadowCache.md §14.2 の (b))
};
ConstantBuffer<MeshletShadowRasterConstants> gMeshletShadowRaster : register(b2);

// world → ライト clip。フィットモードでは列 4 本(Matrix44f レイアウト)をバッファから読んで合成する。
float4 TransformToLightClip(float3 positionWorld)
{
    if (gMeshletShadowRaster.cascadeFitSrv != 0xFFFFFFFFu)
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.cascadeFitSrv;
        const uint base = gMeshletShadowRaster.cascadeFitOffsetBytes;
        const float4 col0 = asfloat(fit.Load4(base + 0));
        const float4 col1 = asfloat(fit.Load4(base + 16));
        const float4 col2 = asfloat(fit.Load4(base + 32));
        const float4 col3 = asfloat(fit.Load4(base + 48));
        return col0 * positionWorld.x + col1 * positionWorld.y + col2 * positionWorld.z + col3;
    }
    return mul(gMeshletShadowRaster.viewProj, float4(positionWorld, 1.0));
}

// worldPos はポイント距離 PS が使う(かつ Slang の「SV_Position 単独だと out vertices 修飾が落ちる」
// 既知バグの回避を兼ねる。VisBufferRaster.slang 参照)。
struct MeshletShadowVertex
{
    float4 position : SV_Position;
    float3 positionWorld : WORLD_POS;
};

// 1 グループ = 1 スロット(= 可視メッシュレット 1 個)。VisBuffer ラスタと同じスレッド構成。
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
[shader("mesh")]
void MsMeshletShadowRaster(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    OutputVertices<MeshletShadowVertex, kMeshletMaxVertices> outVertices,
    OutputIndices<uint3, kMeshletMaxTriangles> outTriangles)
{
    // 相2(二相 render-once の復活分)は密リストの追記領域 [n1, n1+n2) を描くため、slot に
    // counters[byte8](= 相1の生存数 n1)を足す(VisBufferRaster と同じ規約)。
    const uint thread = groupThreadId.x;
    const bool binnedMode = gMeshletShadowRaster.opaqueBin != 0xFFFFFFFFu;
    uint slot;
    bool overflow;
    if (binnedMode)
    {
        // 不透明のビンの区画(MeshletShadowBin.slang)。区画の外 = タイル化の端数グループ(隣のビンを読まない)。
        // slot は可視リストの絶対位置(相 2 でも追記の先頭を足し直さない)。
        ByteAddressBuffer ranges = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.binRangesSrv;
        const uint2 range = ranges.Load2(gMeshletShadowRaster.opaqueBin * 8u);
        const uint flat = FlatTiledGroupIndex(groupId);
        const bool outside = flat >= range.y;
        ByteAddressBuffer binned = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.binnedListSrv;
        slot = outside ? 0 : binned.Load((range.x + flat) * 4u);
        overflow = outside || (slot >= gMeshletShadowRaster.visibleMeshletCapacity);
    }
    else
    {
        uint slotBase = 0;
        if (gMeshletShadowRaster.slotBaseFromCounters != 0)
        {
            ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.countersSrv;
            slotBase = counters.Load(8);
        }
        slot = slotBase + FlatTiledGroupIndex(groupId);
        overflow = (slot >= gMeshletShadowRaster.visibleMeshletCapacity);
    }

    const uint2 visible = LoadVisibleListEntry(gMeshletShadowRaster.visibleListSrv, overflow ? 0 : slot);
    const bool empty = overflow || (visible.y == kEmptyMeshlet); // カリング済み or 端数グループ

    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gMeshletShadowRaster.instancesSrv, gMeshletShadowRaster.meshesSrv, empty ? 0 : visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);

    // ビンの起動: Masked でないこと・片面 / 両面はビンで決まっている(この dispatch の PSO の cull と一致)= スロット表を読まない。
    // 全体の起動: 両面スロットは cull None の別 dispatch(twoSidedPass=1)が描く。逆にその dispatch は片面スロットを描かない。
    // Masked のスロットは描かない(深度はバケット毎の MsMeshletShadowRasterMasked、距離マップは従来経路が描く)。
    // 多材質クラスタ(MeshletMultiMaterialClusters.md R7 / R8)は範囲ごとに同じ述語で採否を決める(ビンの起動でも自分のビンの範囲だけ =
    // ビンの twoSidedPass はビンの片面 / 両面と一致する)。単一材質のビンの起動は今どおりスロット表を読まない。
    const bool needsSlot = gMeshletShadowRaster.hasMaskedBuckets != 0 || gMeshletShadowRaster.hasTwoSidedBuckets != 0;
    const bool multiMaterial = !empty && MeshletIsMultiMaterial(header);
    MeshletRangeSelection selection = {};
    const uint rangeCount = empty ? 0 : MeshletMaterialRangeCount(header);
    [loop]
    for (uint r = 0; r < rangeCount; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        bool keep = true;
        if (!binnedMode || multiMaterial)
        {
            const uint bucketWord = needsSlot
                ? LoadMeshletSlotRecord(gMeshletShadowRaster.slotsSrv, instance.slotTableOffset, range.slot).y : 0u;
            const bool masked = gMeshletShadowRaster.hasMaskedBuckets != 0 && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked);
            const bool twoSided = gMeshletShadowRaster.hasTwoSidedBuckets != 0 && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketTwoSided);
            keep = !masked && twoSided == (gMeshletShadowRaster.twoSidedPass != 0);
        }
        if (keep)
        {
            MeshletSelectRange(selection, r, range.triangleCount);
        }
    }
    const uint triangleCount = selection.keptTriangles;
    const uint vertexCount = triangleCount != 0 ? MeshletVertexCount(header) : 0;

    // SetMeshOutputCounts は 1 グループ 1 回だけ(空きスロットも 0,0 を宣言して通す)。
    SetMeshOutputCounts(vertexCount, triangleCount);

    // 頂点は最大 kMeshletMaxVertices(cook は 255 まで)なので 128 スレッドで 2 周する(MeshletCookQuality.md §114.12)。
    for (uint vertexIndex = thread; vertexIndex < vertexCount; vertexIndex += 128)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, vertexIndex);
        ByteAddressBuffer vertices = instance.VerticesGroupUniform();
        const float3 positionLocal = ApplyFoliageWind(instance, vertices, globalVertex,
            LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gMeshletShadowRaster.windSrv, true);
        const float3 positionWorld = TransformPoint(instance, positionLocal);

        MeshletShadowVertex vertex;
        vertex.position = TransformToLightClip(positionWorld);
        vertex.positionWorld = positionWorld;
        outVertices[vertexIndex] = vertex;
    }

    if (thread < triangleCount)
    {
        // 片面は cull Back = 巻き順に依存するので、鏡映インスタンスは添字を入れ替えて非鏡映と同じ向きにする
        // (VisBufferRaster と同じ。PSO は非鏡映の 1 種で済む)。
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        const uint triangle = MeshletSelectedTriangleIndex(meshletData, instance.trianglesOffsetBytes, header, selection, thread);
        outTriangles[thread] = LoadMeshletTriangle(
            meshletData, instance.trianglesOffsetBytes, header, triangle, mirrored);
    }
}

// ポイントライト距離マップ(正規化距離 = length/range)。レガシー PsShadowDistance と同一の量を返す
// (ライティング側の比較サンプリングは経路差を知らない)。
[shader("pixel")]
float PsMeshletShadowDistance(MeshletShadowVertex vertex) : SV_Target0
{
    return length(vertex.positionWorld - gMeshletShadowRaster.lightPosition) * gMeshletShadowRaster.invRange;
}

// ---- Masked(アルファテスト)の深度。Docs/Design/MeshletShadowMasked.md ----
// バケット毎に「この MS + 主ビューのマスク評価 PS(VisBufferMaskPixelStage<GeneratedMaterial>。cook 産)」の
// メッシュ PSO(色ターゲット無し = PS の payload 出力は捨てられる)で、**そのバケットのビン**(MeshletShadowBin.slang が
// 振り分けた区画)だけを起動する。1 グループ = ビンの 1 要素。インポスタ(共有 MS も向きの変換をしないので影を落とさない)は 0 三角形。
// 距離フェードは影の対象外(共有 MS と同じ)= fade は必ず 0(マスク PS は fade 0 では棄却しない)。
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
[shader("mesh")]
void MsMeshletShadowRasterMasked(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    OutputVertices<VisBufferMaskVertex, kMeshletMaxVertices> outVertices,
    OutputIndices<uint3, kMeshletMaxTriangles> outTriangles,
    OutputPrimitives<VisBufferMaskPrimitive, kMeshletMaxTriangles> outPrimitives)
{
    // ビンの区画からこのグループの可視リストの slot を引く(区画の外 = タイル化の端数グループ)。
    ByteAddressBuffer ranges = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.binRangesSrv;
    const uint2 range = ranges.Load2((gMeshletShadowRaster.maskedShadowBucket * 2u + 0u) * 8u); // HW のビン
    const uint flat = FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    const bool outside = flat >= range.y;
    ByteAddressBuffer binned = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.binnedListSrv;
    const uint slot = outside ? 0 : binned.Load((range.x + flat) * 4u);
    const bool overflow = outside || (slot >= gMeshletShadowRaster.visibleMeshletCapacity);

    const uint2 visible = LoadVisibleListEntry(gMeshletShadowRaster.visibleListSrv, overflow ? 0 : slot);
    const bool empty = overflow || (visible.y == kEmptyMeshlet);

    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gMeshletShadowRaster.instancesSrv, gMeshletShadowRaster.meshesSrv, empty ? 0 : visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);

    // このバケットの範囲だけ(多材質クラスタ = R8。主ビューの MsVisBufferRasterMasked と同じ形)。
    MeshletRangeSelection selection = {};
    uint singleParamOffset = 0;
    const uint rangeCount = (empty || (instance.flags & kMeshletInstanceFlagImpostor) != 0) ? 0 : MeshletMaterialRangeCount(header);
    [loop]
    for (uint r = 0; r < rangeCount; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        const uint2 slotRecord = LoadMeshletSlotRecord(gMeshletShadowRaster.slotsSrv, instance.slotTableOffset, range.slot);
        if (slotRecord.y != kMeshletSlotBucketUnused && MeshletSlotBucket(slotRecord.y) == gMeshletShadowRaster.maskedShadowBucket)
        {
            MeshletSelectRange(selection, r, range.triangleCount);
            singleParamOffset = slotRecord.x;
        }
    }
    const uint triangleCount = selection.keptTriangles;
    const uint vertexCount = triangleCount != 0 ? MeshletVertexCount(header) : 0;

    SetMeshOutputCounts(vertexCount, triangleCount);

    // 頂点は最大 kMeshletMaxVertices(cook は 255 まで)なので 128 スレッドで 2 周する(MeshletCookQuality.md §114.12)。
    for (uint vertexIndex = thread; vertexIndex < vertexCount; vertexIndex += 128)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, vertexIndex);
        ByteAddressBuffer vertices = instance.VerticesGroupUniform();
        const uint vertexBase = globalVertex * kMeshVertexStrideBytes;
        const float2 uv = LoadMeshVertex(vertices, vertexBase).uv;
        const float3 positionLocal = ApplyFoliageWind(instance, vertices, globalVertex,
            LoadMeshVertexPosition(vertices, vertexBase), gMeshletShadowRaster.windSrv, true);
        const float3 positionWorld = TransformPoint(instance, positionLocal);

        VisBufferMaskVertex vertex;
        vertex.position = TransformToLightClip(positionWorld);
        vertex.uv0 = uv;
        const MeshVertexAttributes attributes = LoadMeshVertexAttributes(vertices, vertexBase, uv);
        vertex.color0 = attributes.color0;
        vertex.uv1 = attributes.uv1;
        vertex.positionWS = positionWorld;
        outVertices[vertexIndex] = vertex;
    }

    if (thread < triangleCount)
    {
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        uint rangeSlot;
        const uint triangle = MeshletSelectedTriangle(meshletData, instance.trianglesOffsetBytes, header, selection, thread, rangeSlot);
        outTriangles[thread] = LoadMeshletTriangle(
            meshletData, instance.trianglesOffsetBytes, header, triangle, mirrored);

        VisBufferMaskPrimitive primitive;
        primitive.payload = 0; // 影は payload を使わない(色ターゲット無し)
        primitive.paramOffsetBytes = MeshletIsMultiMaterial(header)
            ? LoadMeshletSlotRecord(gMeshletShadowRaster.slotsSrv, instance.slotTableOffset, rangeSlot).x : singleParamOffset;
        primitive.materialBufferSrv = gMeshletShadowRaster.materialBufferSrv;
        primitive.timeSeconds = gMeshletShadowRaster.timeSeconds;
        // 距離フェードは影の対象外(下位 9 bit = 0)。bit 9 = マスクのテクスチャを mip tail でクランプ(r.Shadow.Masked.TailMips)。
        primitive.fade = gMeshletShadowRaster.maskedTailMips != 0 ? kMaskPrimitiveClampToTailMip : 0u;
        outPrimitives[thread] = primitive;
    }
}
