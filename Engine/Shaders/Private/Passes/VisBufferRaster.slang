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
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.FoliageFade; // 距離フェードのディザ(GPU 生成範囲。Foliage.md M7)
import ZnShaders.Scene.FoliageImpostor; // 八面体インポスタの頂点フック(Foliage.md M6)
import ZnShaders.Scene.MeshVertex;
// masked 用 varying 契約(cook 済みマスク評価 PS と共有する凍結契約)。
import ZnShaders.Shading.VisBufferRasterMask;
import ZnShaders.Scene.ZenMaterial; // テスト材(TestHalfMaskMaterial)の IMaterial 実装用

// パス定数(b2)。C++ は生成ミラー(VisBufferRaster.MsVisBufferRaster.g.h)を充填する。
struct VisBufferRasterConstants
{
    float4x4 viewProj;
    uint visibleListSrv; // raw: uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;   // MeshletInstanceGpu 配列(80B。MeshletGpuScene と同レイアウト)
    uint slotClassSrv;   // ハイブリッド分類(uint/slot: 0=HW, 1=SW)。カリングが1回だけ判定して書いた結果
    uint useSlotClass;   // 1 = ハイブリッド(slotClassSrv の SW スロットをスキップ)。0=全描画

    uint countersSrv;         // カリングの counters(byte8 = 相1の生存クラスタ数)。相2 ラスタの slotBase 用
    uint slotBaseFromCounters; // 1 = slot に counters[byte8] を足す(相2 = 密リストの追記領域 [n1,n1+n2) を描く)
    uint overdrawUav;         // Overdraw デバッグビュー: 画素毎カウンタ(raw UAV uint × w×h)。0xFFFFFFFF = 計上しない
    uint visibleMeshletCapacity; // タイル化 dispatch の端数グループ判定(slot >= capacity = 空回り)

    // ---- Masked(アルファテスト)統合 ----
    uint slotsSrv;           // スロットテーブル(8B {paramOffset, bucketWord})
    uint materialBufferSrv;  // 共有マテリアルパラメータバッファ(masked PS の params 引き先)
    uint hasMaskedBuckets;   // 1 = シーンに masked バケットがある(0 = スロットを読まない。opaque 経路の追加コストもゼロ)
    uint maskedRasterBucket; // MsVisBufferRasterMasked が描く対象バケット(バケット毎 dispatch)
    float timeSeconds;       // 経過時間 秒(masked PS の SurfaceContext.time へ primitive 経由で転写)
    uint overdrawWidth;      // Overdraw: カウンタの行ストライド(画素)
    uint overdrawPixelCount; // Overdraw: CsOverdrawClear のクリア要素数(w×h)
    uint mergeSrcSrv;        // CsMergePayload: 相2 専用 payload(Texture2D<uint>)。非 0 画素だけ本体へ書く
    uint mergeDstUav;        // CsMergePayload: 本体 VisBuffer(RWTexture2D<uint>)
    uint mergeWidth;         // CsMergePayload: 画素インデックス→(x,y) の行幅
    uint mergePixelCount;    // CsMergePayload: 要素数(w×h)
    // ---- TwoSided(両面)統合(Foliage.md M1)----
    uint hasTwoSidedBuckets; // 1 = シーンに TwoSided バケットがある(opaque 経路は cull None の別 dispatch が描く)
    uint twoSidedPass;       // 1 = この dispatch は TwoSided バケット**だけ**を描く(PSO = cull None)/ 0 = それ以外
    uint windSrv;            // 植生の風(FoliageWindGpu 32B raw SRV。0xFFFFFFFF = 無し)
    uint impostorViewsPerAxis; // インポスタのアトラス分割(N×N。0 = インポスタ無し)
    uint meshesSrv;          // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    float3 cameraPos;        // カメラ(インポスタのビルボード正対)
    float _pad5;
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
    nointerpolation uint fade : VIS_FADE; // 距離フェード(instance.flags bit 8..15。0 = 不透明)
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
        LoadMeshletInstance(gVisBufferRaster.instancesSrv, gVisBufferRaster.meshesSrv, empty ? 0 : visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);

    // ハイブリッド分類はカリング(CsMeshletCull)が1回だけ判定した結果を読む(SW スロットをスキップ)。
    // ラスタ側での再計算は FMA 契約の差で SW と食い違う(穴/二重描画)ため禁止。
    const bool skipSmall = gVisBufferRaster.useSlotClass != 0 && !empty
        && MeshletSlotIsSw(gVisBufferRaster.slotClassSrv, slot);
    // 範囲(材質)ごとに採否を決める(多材質クラスタ = MeshletMultiMaterialClusters.md R3 (c)。単一材質 = 範囲 1 つで今と同じ)。
    // Masked スロットは opaque uber PSO では描かない(MsVisBufferRasterMasked のバケット毎 dispatch が描く)。
    // TwoSided スロットは cull None の別 dispatch(twoSidedPass=1)が描く。逆にその dispatch は片面スロットを描かない。
    // hasMaskedBuckets / hasTwoSidedBuckets がどちらも 0 ならスロットを読まない(コンテンツが無い限り追加コストは無い)。
    const bool needsSlot = gVisBufferRaster.hasMaskedBuckets != 0 || gVisBufferRaster.hasTwoSidedBuckets != 0;
    MeshletRangeSelection selection = {};
    const uint rangeCount = (empty || skipSmall) ? 0 : MeshletMaterialRangeCount(header);
    [loop]
    for (uint r = 0; r < rangeCount; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        const uint bucketWord = needsSlot ? LoadMeshletSlotRecord(gVisBufferRaster.slotsSrv, instance.slotTableOffset, range.slot).y : 0u;
        const bool masked = gVisBufferRaster.hasMaskedBuckets != 0 && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked);
        const bool twoSided = gVisBufferRaster.hasTwoSidedBuckets != 0 && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketTwoSided);
        if (!masked && twoSided == (gVisBufferRaster.twoSidedPass != 0))
        {
            MeshletSelectRange(selection, r, range.triangleCount);
        }
    }
    const uint triangleCount = selection.keptTriangles;
    const uint vertexCount = triangleCount != 0 ? MeshletVertexCount(header) : 0;

    // **SetMeshOutputCounts は 1 グループにつき 1 回しか呼べない**(DXC が弾く)ので、空きスロットも
    // 早期 return させず「0 個を出力する」と宣言して通す(以降のループは空回りする)。
    SetMeshOutputCounts(vertexCount, triangleCount);

    // 頂点は最大 kMeshletMaxVertices(cook は 255 まで)なので 128 スレッドで 2 周する(MeshletCookQuality.md §114.12)。
    for (uint vertexIndex = thread; vertexIndex < vertexCount; vertexIndex += 128)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, vertexIndex);
        ByteAddressBuffer vertices = instance.VerticesGroupUniform();
        float2 impostorUv = float2(0.0, 0.0);
        const float3 positionLocal = ApplyImpostorVertexInstance(instance, gVisBufferRaster.cameraPos,
            gVisBufferRaster.impostorViewsPerAxis,
            ApplyFoliageWind(instance, vertices, globalVertex,
                LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gVisBufferRaster.windSrv, true),
            impostorUv);
        const float3 positionWorld = TransformPoint(instance, positionLocal);

        VisBufferVertex vertex;
        vertex.position = mul(gVisBufferRaster.viewProj, float4(positionWorld, 1.0));
        vertex._slangMeshPad = 0;
        outVertices[vertexIndex] = vertex;
    }

    if (thread < triangleCount)
    {
        // ミラー(負スケール)は巻き順が画面上で反転し CullMode::Back が表面を消すため、
        // インデックス順を入れ替えて補正する(リゾルブは巻き順非依存なので payload はそのまま)。
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        const uint triangle = MeshletSelectedTriangleIndex(meshletData, instance.trianglesOffsetBytes, header, selection, thread);
        outTriangles[thread] = LoadMeshletTriangle(
            meshletData, instance.trianglesOffsetBytes, header, triangle, mirrored);

        VisBufferPrimitive primitive;
        primitive.payload = ((slot << 7) | triangle) + 1; // 0 = 無効(クリア値)。元の三角形番号(形式不変)
        primitive.fade = FoliageFadeByte(instance.flags);
        outPrimitives[thread] = primitive;
    }
}

[shader("pixel")]
uint PsVisBufferRaster(VisBufferVertex vertex, VisBufferPrimitive primitive) : SV_Target0
{
    // 距離フェード(GPU 生成の植生): ラスタ段でディザ棄却 = 深度もペイロードも書かない。
    if (FoliageFadeDiscard(primitive.fade, vertex.position.xy))
    {
        discard;
    }
    // Overdraw デバッグビュー: 深度テスト前の全フラグメントを画素毎に数える(UAV 書きで early-Z が外れる =
    // 「ラスタが何回この画素を触ったか」がそのまま出る)。overdrawUav が無効なら分岐ごと消える。
    if (gVisBufferRaster.overdrawUav != 0xFFFFFFFF)
    {
        RWByteAddressBuffer overdraw = (DescriptorHandle<RWByteAddressBuffer>)gVisBufferRaster.overdrawUav;
        const uint2 p = uint2(vertex.position.xy);
        uint original;
        overdraw.InterlockedAdd((p.y * gVisBufferRaster.overdrawWidth + p.x) * 4, 1u, original);
    }
    return primitive.payload;
}

// Overdraw カウンタのクリア(uint × w×h を 0 へ)。Overdraw デバッグビューのフレームだけ積まれる。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsOverdrawClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint i = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (i >= gVisBufferRaster.overdrawPixelCount)
    {
        return;
    }
    RWByteAddressBuffer overdraw = (DescriptorHandle<RWByteAddressBuffer>)gVisBufferRaster.overdrawUav;
    overdraw.Store(i * 4, 0u);
}

// 相2(追記)payload を本体 VisBuffer へ合流: 相2 が実際に描いた(非 0)画素だけ上書きする。
// 相2 は専用のクリア済み payload に描く(追記リゾルブが「相2 勝ち画素」だけを評価するため)が、
// 後段(ピッキング / デバッグビュー / velocity)は **相1+相2 の最終 payload** を読む契約なので、
// ここで本体へ戻す。深度は相2 ラスタが本体へ直接書いているのでそのまま。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMergePayload(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint i = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (i >= gVisBufferRaster.mergePixelCount)
    {
        return;
    }
    const uint2 p = uint2(i % gVisBufferRaster.mergeWidth, i / gVisBufferRaster.mergeWidth);
    Texture2D<uint> src = (DescriptorHandle<Texture2D<uint>>)gVisBufferRaster.mergeSrcSrv;
    const uint payload = src.Load(int3(p, 0));
    if (payload != 0)
    {
        RWTexture2D<uint> dst = (DescriptorHandle<RWTexture2D<uint>>)gVisBufferRaster.mergeDstUav;
        dst[p] = payload;
    }
}

// ---- Masked(アルファテスト)経路 ----
// バケット毎に「この MS + cook 産マスク評価 PS(VisBufferMaskPixelStage<GeneratedMaterial>)」の
// メッシュ PSO で DispatchMeshIndirect する(args は opaque と同一 = 可視リスト全域。対象バケット以外の
// スロットは縮退 = リゾルブの bucket-discard と同型)。UV を varying で渡し、パラメータの引き先
// (paramOffset / materialBufferSrv)は per-primitive 属性で渡す(cook 済み PS はエンジン b2 を読まない)。
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
[shader("mesh")]
void MsVisBufferRasterMasked(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    OutputVertices<VisBufferMaskVertex, kMeshletMaxVertices> outVertices,
    OutputIndices<uint3, kMeshletMaxTriangles> outTriangles,
    OutputPrimitives<VisBufferMaskPrimitive, kMeshletMaxTriangles> outPrimitives)
{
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
    const bool empty = overflow || (visible.y == kEmptyMeshlet);

    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gVisBufferRaster.instancesSrv, gVisBufferRaster.meshesSrv, empty ? 0 : visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, empty ? 0 : visible.y);

    // このバケットの masked スロットの範囲だけを描く(他バケット/opaque の範囲は出さない。R4)。masked を含むクラスタは SW/hybrid の
    // 分類対象外(常に HW)なので slotClass は見ない。
    MeshletRangeSelection selection = {};
    uint singleParamOffset = 0; // 単一材質のパラメータの引き先(三角形ごとに読み直さない)
    const uint rangeCount = empty ? 0 : MeshletMaterialRangeCount(header);
    [loop]
    for (uint r = 0; r < rangeCount; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        const uint2 slotRecord = LoadMeshletSlotRecord(gVisBufferRaster.slotsSrv, instance.slotTableOffset, range.slot);
        if (slotRecord.y != kMeshletSlotBucketUnused && MeshletSlotBucket(slotRecord.y) == gVisBufferRaster.maskedRasterBucket)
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
        float2 uv = LoadMeshVertex(vertices, vertexBase).uv;
        const float3 positionLocal = ApplyImpostorVertexInstance(instance, gVisBufferRaster.cameraPos,
            gVisBufferRaster.impostorViewsPerAxis,
            ApplyFoliageWind(instance, vertices, globalVertex,
                LoadMeshVertexPosition(vertices, vertexBase), gVisBufferRaster.windSrv, true),
            uv);
        const float3 positionWorld = TransformPoint(instance, positionLocal);

        VisBufferMaskVertex vertex;
        vertex.position = mul(gVisBufferRaster.viewProj, float4(positionWorld, 1.0));
        vertex.uv0 = uv;
        const MeshVertexAttributes attributes = LoadMeshVertexAttributes(vertices, vertexBase, uv);
        vertex.color0 = attributes.color0;
        vertex.uv1 = attributes.uv1;
        vertex.positionWS = positionWorld; // マスクの World Position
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
        primitive.payload = ((slot << 7) | triangle) + 1; // 0 = 無効(opaque と同一の凍結契約)。元の三角形番号
        // パラメータの引き先は範囲(三角形)の slot ごと(per-primitive 属性 = cook 済みマスク PS の契約は不変)。
        primitive.paramOffsetBytes = MeshletIsMultiMaterial(header)
            ? LoadMeshletSlotRecord(gVisBufferRaster.slotsSrv, instance.slotTableOffset, rangeSlot).x : singleParamOffset;
        primitive.materialBufferSrv = gVisBufferRaster.materialBufferSrv;
        primitive.timeSeconds = gVisBufferRaster.timeSeconds;
        primitive.fade = FoliageFadeByte(instance.flags);
        outPrimitives[thread] = primitive;
    }
}

// ---- テスト専用(RendererTests)。cook を介さずに masked 経路(バケット毎 dispatch・opaque スキップ・
//      varying/テンプレート契約)を検証するためのマスク材: uv.x >= 0.5 の画素を落とす。
//      参照されない限り PSO 化されない(実行時コストなし)。
struct TestHalfMaskParams
{
    uint _unused;
};
struct TestHalfMaskMaterial : IMaterial
{
    typedef TestHalfMaskParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = true;

    override bool alphaTestPasses(SurfaceContext ctx, TestHalfMaskParams params)
    {
        return ctx.uv0.x < 0.5;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, TestHalfMaskParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(1.0, 1.0, 1.0);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 1.0;
        surface.metallic = 0.0;
        surface.emissive = float3(0.0, 0.0, 0.0);
        surface.alpha = 1.0;
        return surface;
    }
};

[shader("pixel")]
uint PsVisBufferRasterMaskedTest(VisBufferMaskVertex vertex, VisBufferMaskPrimitive primitive) : SV_Target0
{
    return VisBufferMaskPixelStage<TestHalfMaskMaterial>(vertex, primitive);
}

// 頂点カラー / UV1 がマスク経路へ届くことの検証材(VertexColorUv1.md §3.2): 頂点 α > 0.5 かつ uv1.y > 0.5 の画素だけ残す。
// 色が届かない(白)と α 側が全部残り、UV1 が届かない(= UV0 = 0)と全部落ちる。
struct TestVertexAttributeMaskMaterial : IMaterial
{
    typedef TestHalfMaskParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = true;

    override bool alphaTestPasses(SurfaceContext ctx, TestHalfMaskParams params)
    {
        return ctx.color0.a > 0.5 && ctx.uv1.y > 0.5;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, TestHalfMaskParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(1.0, 1.0, 1.0);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 1.0;
        surface.metallic = 0.0;
        surface.emissive = float3(0.0, 0.0, 0.0);
        surface.alpha = 1.0;
        return surface;
    }
};

[shader("pixel")]
uint PsVisBufferRasterVertexAttributeMaskTest(VisBufferMaskVertex vertex, VisBufferMaskPrimitive primitive) : SV_Target0
{
    return VisBufferMaskPixelStage<TestVertexAttributeMaskMaterial>(vertex, primitive);
}

// パラメータ・時刻・ワールド位置がマスク経路へ届くことの検証材(Docs/Design/MeshletShadowMasked.md §4):
// positionWS.x < split + time × timeScale の画素だけ残す。パラメータの引き先(paramOffset / materialBufferSrv)・時刻・
// ワールド位置のどれかが届かないと、残る範囲が期待(split = 0・timeScale = 1・time = 0.25 で x < 0.25)からずれる。
struct TestParamTimeMaskParams
{
    float split;
    float timeScale;
    float2 _pad;
};
struct TestParamTimeMaskMaterial : IMaterial
{
    typedef TestParamTimeMaskParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = true;

    override bool alphaTestPasses(SurfaceContext ctx, TestParamTimeMaskParams params)
    {
        return ctx.positionWS.x < params.split + ctx.time * params.timeScale;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, TestParamTimeMaskParams params)
    {
        MaterialSurface surface;
        surface.baseColor = float3(1.0, 1.0, 1.0);
        surface.normalWS = ctx.normalWS;
        surface.roughness = 1.0;
        surface.metallic = 0.0;
        surface.emissive = float3(0.0, 0.0, 0.0);
        surface.alpha = 1.0;
        return surface;
    }
};

[shader("pixel")]
uint PsVisBufferRasterParamTimeMaskTest(VisBufferMaskVertex vertex, VisBufferMaskPrimitive primitive) : SV_Target0
{
    return VisBufferMaskPixelStage<TestParamTimeMaskMaterial>(vertex, primitive);
}
