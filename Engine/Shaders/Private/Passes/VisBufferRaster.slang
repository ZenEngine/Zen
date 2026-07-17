// VisBuffer ラスタ(HW 経路)。カリングが出した可視メッシュレットを **メッシュシェーダ**で描き、
// R32_UINT へ `(visibleSlot << 7 | triangleIndex) + 1` を書く(0 = 無効。uint RTV のクリア値)。
// 深度は通常の reverse-Z depth test/write。マテリアルはここでは評価しない(後段のマテリアルリゾルブが
// VisBuffer をデコードして G-Buffer を書く)。
//
// **1 スレッドグループ = 1 スロット(= 可視メッシュレット 1 個)**。スロット番号は SV_GroupID がそのまま
// 与えるので、頂点 ID からの逆算は存在しない。グループ数は GPU(カリングのスキャン)が
// D3D12_DISPATCH_MESH_ARGUMENTS に書き、DispatchMeshIndirect で 1 コマンド発行する。
//
// payload は **per-primitive 属性**として渡す(三角形ごとに 1 個。頂点複製が不要)。
// フォーマットは cook 済みマテリアルの resolve DXIL と共有する凍結契約なので変更しないこと。

// データ契約(インスタンスレコード/メッシュレットヘッダ/可視リスト)は共有モジュールに一元化。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.MeshVertex;

// パス定数(b2)。C++ は生成ミラー(VisBufferRaster.MsVisBufferRaster.g.h)を充填する。
struct VisBufferRasterConstants
{
    float4x4 viewProj;
    uint visibleListSrv; // raw: uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;   // MeshletInstanceGpu 配列(128B。MeshletGpuScene と同レイアウト)
    uint slotClassSrv;   // ハイブリッド分類(uint/slot: 0=HW, 1=SW)。カリングが1回だけ判定して書いた結果
    uint useSlotClass;   // 1 = ハイブリッド(slotClassSrv の SW スロットをスキップ)。0=全描画

    uint countersSrv;         // カリングの counters(byte8 = 相1の生存クラスタ数)。相2 ラスタの slotBase 用
    uint slotBaseFromCounters; // 1 = slot に counters[byte8] を足す(相2 = 密リストの追記領域 [n1,n1+n2) を描く)
    uint _pad0;
    uint visibleMeshletCapacity; // タイル化 dispatch の端数グループ判定(slot >= capacity = 空回り)
};
ConstantBuffer<VisBufferRasterConstants> gVisBufferRaster : register(b2);

// **Slang の罠(2026.5.2)**: 頂点構造体が SV_Position **だけ**だと、HLSL 出力で `out vertices` 修飾子が
// 落ちて DXC が「Semantic SV_Position is invalid for shader model: ms」で弾く。ユーザー定義の varying を
// 1 つでも持たせると正しく出るため、未使用のダミーを 1 つ置いている(nointerpolation = 補間コスト無し)。
struct VisBufferVertex
{
    float4 position : SV_Position;
    nointerpolation uint _slangMeshPad : MESH_PAD;
};

struct VisBufferPrimitive
{
    nointerpolation uint payload : VIS_PAYLOAD;
};

// 1 グループ = 1 メッシュレット。スレッド数はメッシュレットの上限(頂点 64 / 三角形 124)を 1 パスで
// 捌ける 128 に取る(頂点は先頭 64 スレッド、三角形は先頭 124 スレッドが担当)。
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
[shader("mesh")]
void MsVisBufferRaster(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    OutputVertices<VisBufferVertex, kMeshletMaxVertices> outVertices,
    OutputIndices<uint3, kMeshletMaxTriangles> outTriangles,
    OutputPrimitives<VisBufferPrimitive, kMeshletMaxTriangles> outPrimitives)
{
    // 2D タイル化 dispatch(65535 上限対策)。端数グループ(slot >= capacity)は 0 出力で空回り
    // (capacity 超のスロットは可視リストの範囲外 = OOB 読みの 0 が空きマーカーに一致しないため必須)。
    // 相2(二相 render-once の復活分)は密リストの追記領域 [n1, n1+n2) を描くため、slot に
    // counters[byte8](= 相1の生存数 n1)を足す = payload のスロット空間が相1と一本化される。
    uint slotBase = 0;
    if (gVisBufferRaster.slotBaseFromCounters != 0)
    {
        ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gVisBufferRaster.countersSrv;
        slotBase = counters.Load(8);
    }
    const uint slot = slotBase + FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    const bool overflow = (slot >= gVisBufferRaster.visibleMeshletCapacity);

    const uint2 visible = LoadVisibleListEntry(gVisBufferRaster.visibleListSrv, overflow ? 0 : slot);
    const bool empty = overflow || (visible.y == kEmptyMeshlet); // カリング済み or 端数グループ

    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gVisBufferRaster.instancesSrv, empty ? 0 : visible.x);
    ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)instance.meshletBufferSrv;
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);

    // ハイブリッド分類はカリング(CsMeshletCull)が1回だけ判定した結果を読む(SW スロットをスキップ)。
    // ラスタ側での再計算は FMA 契約の差で SW と食い違う(穴/二重描画)ため禁止。
    const bool skipSmall = gVisBufferRaster.useSlotClass != 0 && !empty
        && MeshletSlotIsSw(gVisBufferRaster.slotClassSrv, slot);
    const uint vertexCount = (empty || skipSmall) ? 0 : MeshletVertexCount(header);
    const uint triangleCount = (empty || skipSmall) ? 0 : MeshletTriangleCount(header);

    // **SetMeshOutputCounts は 1 グループにつき 1 回しか呼べない**(DXC が弾く)ので、空きスロットも
    // 早期 return させず「0 個を出力する」と宣言して通す(以降のループは空回りする)。
    SetMeshOutputCounts(vertexCount, triangleCount);

    if (thread < vertexCount)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, thread);
        ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)instance.vertexBufferSrv;
        const float3 positionLocal = LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes);
        const float3 positionWorld = TransformPoint(instance, positionLocal);

        VisBufferVertex vertex;
        vertex.position = mul(gVisBufferRaster.viewProj, float4(positionWorld, 1.0));
        vertex._slangMeshPad = 0;
        outVertices[thread] = vertex;
    }

    if (thread < triangleCount)
    {
        // ミラー(負スケール)は巻き順が画面上で反転し CullMode::Back が表面を消すため、
        // インデックス順を入れ替えて補正する(リゾルブは巻き順非依存なので payload はそのまま)。
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        outTriangles[thread] = LoadMeshletTriangle(
            meshletData, instance.trianglesOffsetBytes, header, thread, mirrored);

        VisBufferPrimitive primitive;
        primitive.payload = ((slot << 7) | thread) + 1; // 0 = 無効(クリア値)
        outPrimitives[thread] = primitive;
    }
}

[shader("pixel")]
uint PsVisBufferRaster(VisBufferVertex vertex, VisBufferPrimitive primitive) : SV_Target0
{
    return primitive.payload;
}
