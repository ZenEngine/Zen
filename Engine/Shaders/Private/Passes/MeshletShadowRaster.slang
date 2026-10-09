// メッシュレットシャドウ深度ラスタ(HW メッシュシェーダ)。カリングが出した可視メッシュレットを
// ライト空間(**標準 Z**・CSM ortho / スポット・ポイント透視)で depth-only 描画する。VisBuffer ラスタと
// 同じ「1 グループ = 1 スロット・DispatchMeshIndirect 1 コマンド」だが、payload/ハイブリッド分類/
// slotBase は持たない(シャドウは深度だけ書ければよく、可視リストの中身は使い捨て)。
//
// - depth-only(CSM/スポット): PS 無し(パイプラインが PS を持たない)。
// - 距離マップ(ポイント 6 面): PsMeshletShadowDistance が正規化距離を R16F へ書く
//   (レガシー ShadowDistance.slang の PS と同じ量 = ライティング側の比較と互換)。
//
// 出典: REAC 2025 Capcom スライド 51-66(シャドウのメッシュレット化。SW ラスタ+深度再投影の
// 二相オクルーダまで込みで 6.7ms→2.3ms)。Zen はまず HW MS の depth-only + ライト空間カリング
// (ortho LOD = シャドウテクセル基準)から入る(SW 32bit アトミック/二相オクルーダは後続)。

// データ契約(インスタンスレコード/メッシュレットヘッダ/可視リスト)は共有モジュールに一元化。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.MeshVertex;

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
    uint slotBase = 0;
    if (gMeshletShadowRaster.slotBaseFromCounters != 0)
    {
        ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowRaster.countersSrv;
        slotBase = counters.Load(8);
    }
    const uint slot = slotBase + FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    const bool overflow = (slot >= gMeshletShadowRaster.visibleMeshletCapacity);

    const uint2 visible = LoadVisibleListEntry(gMeshletShadowRaster.visibleListSrv, overflow ? 0 : slot);
    const bool empty = overflow || (visible.y == kEmptyMeshlet); // カリング済み or 端数グループ

    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gMeshletShadowRaster.instancesSrv, gMeshletShadowRaster.meshesSrv, empty ? 0 : visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);

    // 両面スロットは cull None の別 dispatch(twoSidedPass=1)が描く。逆にその dispatch は片面スロットを描かない。
    const bool twoSided = !empty
        && MeshletSlotIsTwoSided(gMeshletShadowRaster.slotsSrv, instance, header, gMeshletShadowRaster.hasTwoSidedBuckets);
    const bool skip = empty || (twoSided != (gMeshletShadowRaster.twoSidedPass != 0));
    const uint vertexCount = skip ? 0 : MeshletVertexCount(header);
    const uint triangleCount = skip ? 0 : MeshletTriangleCount(header);

    // SetMeshOutputCounts は 1 グループ 1 回だけ(空きスロットも 0,0 を宣言して通す)。
    SetMeshOutputCounts(vertexCount, triangleCount);

    if (thread < vertexCount)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, thread);
        ByteAddressBuffer vertices = instance.VerticesGroupUniform();
        const float3 positionLocal = ApplyFoliageWind(instance, vertices, globalVertex,
            LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gMeshletShadowRaster.windSrv, true);
        const float3 positionWorld = TransformPoint(instance, positionLocal);

        MeshletShadowVertex vertex;
        vertex.position = TransformToLightClip(positionWorld);
        vertex.positionWorld = positionWorld;
        outVertices[thread] = vertex;
    }

    if (thread < triangleCount)
    {
        // 片面は cull Back = 巻き順に依存するので、鏡映インスタンスは添字を入れ替えて非鏡映と同じ向きにする
        // (VisBufferRaster と同じ。PSO は非鏡映の 1 種で済む)。
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        outTriangles[thread] = LoadMeshletTriangle(
            meshletData, instance.trianglesOffsetBytes, header, thread, mirrored);
    }
}

// ポイントライト距離マップ(正規化距離 = length/range)。レガシー PsShadowDistance と同一の量を返す
// (ライティング側の比較サンプリングは経路差を知らない)。
[shader("pixel")]
float PsMeshletShadowDistance(MeshletShadowVertex vertex) : SV_Target0
{
    return length(vertex.positionWorld - gMeshletShadowRaster.lightPosition) * gMeshletShadowRaster.invRange;
}
