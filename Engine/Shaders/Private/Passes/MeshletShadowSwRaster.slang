// メッシュレット影の SW ラスタ(不透明・CSM の正射影。Docs/Design/MeshletShadowMasked.md §3.7 の 2 段目)。
// HW のメッシュシェーダは画素 1 個程度の三角形で 2×2 画素単位の無駄が大きいので、影のテクセル程度まで LOD を落とした
// クラスタを compute でラスタし、**32bit の最小値アトミック**(標準 Z = 近いほど小さい。asuint は非負の float で単調)で
// 深度だけを書く。結果は SW が触れたタイルだけの合成(CsShadowSwTileList → VsShadowSwMerge / PsShadowSwMerge)が SV_Depth で
// 影マップへ書き(深度テスト Less = HW の描画と順序に依らず同じ結果)、読んだテクセルを空に戻す(SW 深度は全カスケードで 1 枚。
// Docs/Design/ShadowSwRasterSpeedup.md §5)。
//
// HW の深度 PSO(MeshletShadowPass)と同じ規則に揃える:
// - 面の扱い: 片面は表(固定小数点の符号付き面積が負 = 主ビューと同じ)だけ、両面は両方(ApplyShadowCulling)。鏡映インスタンスは
//   添字を入れ替えて非鏡映と同じ向きにする(LoadMeshletTriangle)。
// - 被覆: top-left 規則・24.8 固定小数点(主ビューの SW ラスタと同じ VisBufferRasterMath)。
// - 深度: 画面で線形補間 → D32 の深度バイアス(固定 32 × 2^(三角形の最大 z の指数 − 23) + 傾き 2.5 × 最大傾き)→ [0,1] に
//   クランプ(depth clip 無し = パンケーキング)。
// - Masked のスロットは描かない(マスク評価はバケット毎の HW の Masked 影 MS)。
// 出典: REAC 2025 Capcom スライド 32(影の SW ラスタ = 32bit アトミックの深度)、GDC2026 Anvil MicroPoly p52
// (SW の結果を深度へ合成してから HW を描く)。

import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Raster.VisBufferRasterMath;

struct MeshletShadowSwRasterConstants
{
    float4x4 viewProj;           // world → ライト clip(標準 Z)。cascadeFitSrv が有効ならそちらを使う

    uint visibleListSrv;         // uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;
    uint meshesSrv;
    uint slotsSrv;

    uint hasMaskedBuckets;       // 1 = Masked のスロットを読み飛ばす
    uint hasTwoSidedBuckets;     // 1 = 両面のスロットは裏面も描く
    uint windSrv;                // 植生の風(0xFFFFFFFF = 無し)
    uint visibleMeshletCapacity;

    uint outputWidth;
    uint outputHeight;
    uint swDepthUav;             // raw: uint × width × height(asuint(深度)。クリア = asuint(1.0))
    uint swDepthSrv;             // 合成パスが読む同じバッファ

    uint cascadeFitSrv;          // 真 SDSM(GPU フィット)。0xFFFFFFFF = viewProj 定数
    uint cascadeFitOffsetBytes;
    float depthBias;             // HW の DepthBias(固定。D32 では 2^(e−23) の倍数)
    float slopeScaledDepthBias;  // HW の SlopeScaledDepthBias

    // カリングが可視リストを [HW 担当][SW 担当] の 2 区画に詰めている(ハイブリッド分類)= SW 区画の先頭は counters[byte16]。
    uint countersSrv;
    // 使ったタイルだけ合成する(Docs/Design/ShadowSwRasterSpeedup.md §5)。タイル = kShadowSwTileSize² テクセル。
    uint tileMarksUav;           // raw: uint × ceil(タイル数 / 32)。SW ラスタが立て、一覧のパスが読んで 0 に戻す
    uint tilesX;                 // ceil(outputWidth / kShadowSwTileSize)
    uint tilesY;
    uint tileListUav;            // 一覧のパスが書く: uint(タイル番号)× タイル数

    uint tileListSrv;            // 合成の VS が読む同じ一覧
    uint mergeArgsUav;           // 一覧のパスが書く DrawIndirect の引数 {6, タイル数, 0, 0}
    uint _pad0;
};
ConstantBuffer<MeshletShadowSwRasterConstants> gShadowSw : register(b2);

static const uint kShadowSwClearDepthBits = 0x3F800000u; // asuint(1.0) = 遠(標準 Z)
static const uint kShadowSwTileSize = 32;                 // 合成のタイル(テクセル)。C++ の kShadowSwTileSize と同じ値

// SW 深度(と印)の初期化。全カスケードで共有する 1 枚をフレームで 1 回だけ(以後は合成が使ったテクセルを、一覧のパスが印を
// 空に戻す = Docs/Design/ShadowSwRasterSpeedup.md §5)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowSwClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint pixel = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (pixel >= gShadowSw.outputWidth * gShadowSw.outputHeight)
    {
        return;
    }
    RWByteAddressBuffer depth = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.swDepthUav;
    depth.Store(pixel * 4, kShadowSwClearDepthBits);
    if (pixel < (gShadowSw.tilesX * gShadowSw.tilesY + 31) / 32)
    {
        RWByteAddressBuffer marks = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.tileMarksUav;
        marks.Store(pixel * 4, 0u);
    }
}

// world → clip の行列(列 4 本)。GPU フィットでもグループで 1 回だけバッファから読む(頂点ごとに 4 回読み直さない)。
groupshared float4 gShadowSwClipCols[4];

// 1 グループ(128 スレッド)= 32 スレッド × kShadowSwClustersPerGroup クラスタ。1 グループ 1 クラスタだと SM に同時に載る
// クラスタが少なく、前処理(可視リスト → インスタンス → ヘッダ → スロット表の依存した読み出し)の待ちを隠せない
// (Docs/Design/ShadowSwRasterSpeedup.md §3〜4)。C++ の kShadowSwClustersPerGroup(MeshletShadowPass.h)と同じ値。
static const uint kShadowSwClustersPerGroup = 4;
static const uint kShadowSwThreadsPerCluster = 32;
groupshared int2 gShadowSwFp[kShadowSwClustersPerGroup * kMeshletMaxVertices];
groupshared float gShadowSwZ[kShadowSwClustersPerGroup * kMeshletMaxVertices];
// sub ごとのクラスタの頂点の包む矩形(24.8 固定小数点)。タイルの印をクラスタ単位で立てる。
groupshared int gShadowSwSubFpMinX[kShadowSwClustersPerGroup];
groupshared int gShadowSwSubFpMinY[kShadowSwClustersPerGroup];
groupshared int gShadowSwSubFpMaxX[kShadowSwClustersPerGroup];
groupshared int gShadowSwSubFpMaxY[kShadowSwClustersPerGroup];

// 三角形 1 枚(投影済み)をラスタする。
void RasterizeShadowTriangle(ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2, bool twoSided,
    int2 screenSize, RWByteAddressBuffer depthBuffer)
{
    const int2 fpMin = min(min(v0.fp, v1.fp), v2.fp);
    const int2 fpMax = max(max(v0.fp, v1.fp), v2.fp);
    const int2 bbMin = max((fpMin - 128 + 255) >> 8, int2(0, 0));
    const int2 bbMax = min((fpMax - 128) >> 8, screenSize - 1);
    if (bbMin.x > bbMax.x || bbMin.y > bbMax.y)
    {
        return; // 画素中心を 1 つも含まない・画面外
    }

    // 影の表は**符号付き面積が負**(ライト基底は右手系 = 主ビューの SW ラスタと同じ規約。ApplyShadowCulling の
    // frontCounterClockwise = true と対)。両面の裏は頂点 1↔2 を入れ替えて表と同じ符号にそろえる。
    int64_t area2 = EdgeFixed(v0.fp, v1.fp, v2.fp);
    if (area2 > 0 && twoSided)
    {
        const ProjectedVertex swap = v1;
        v1 = v2;
        v2 = swap;
        area2 = -area2;
    }
    if (area2 >= 0)
    {
        return; // 裏(片面)or 退化
    }
    const float invArea = 1.0 / (float)area2;

    // D32 の深度バイアス(D3D の規則): 固定分 = DepthBias × 2^(三角形の最大 z の指数 − 23)、傾き分 = SlopeScaled × 画素あたりの
    // 最大傾き。z の画面勾配は平面の式から求める(画素単位。固定小数点 → 画素 = /256)。
    const float2 p0 = float2(v0.fp) / 256.0;
    const float2 p1 = float2(v1.fp) / 256.0;
    const float2 p2 = float2(v2.fp) / 256.0;
    const float det = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
    const float dzdx = ((v1.z - v0.z) * (p2.y - p0.y) - (v2.z - v0.z) * (p1.y - p0.y)) / det;
    const float dzdy = ((v2.z - v0.z) * (p1.x - p0.x) - (v1.z - v0.z) * (p2.x - p0.x)) / det;
    const float maxZ = max(max(max(v0.z, v1.z), v2.z), 1.0e-30);
    const float r = exp2(floor(log2(maxZ)) - 23.0);
    const float bias = gShadowSw.depthBias * r + gShadowSw.slopeScaledDepthBias * max(abs(dzdx), abs(dzdy));

    const int64_t bias0 = IsTopLeftEdge(v1.fp, v2.fp) ? 0 : 1;
    const int64_t bias1 = IsTopLeftEdge(v2.fp, v0.fp) ? 0 : 1;
    const int64_t bias2 = IsTopLeftEdge(v0.fp, v1.fp) ? 0 : 1;
    for (int y = bbMin.y; y <= bbMax.y; ++y)
    {
        for (int x = bbMin.x; x <= bbMax.x; ++x)
        {
            const int2 p = int2(x, y) * 256 + 128;
            const int64_t e0 = EdgeFixed(v1.fp, v2.fp, p);
            const int64_t e1 = EdgeFixed(v2.fp, v0.fp, p);
            const int64_t e2 = EdgeFixed(v0.fp, v1.fp, p);
            if (e0 + bias0 > 0 || e1 + bias1 > 0 || e2 + bias2 > 0)
            {
                continue;
            }
            const float3 bary = float3((float)e0, (float)e1, (float)e2) * invArea;
            const float depth = saturate(bary.x * v0.z + bary.y * v1.z + bary.z * v2.z + bias);
            uint original;
            depthBuffer.InterlockedMin((uint(y) * gShadowSw.outputWidth + uint(x)) * 4, asuint(depth), original);
        }
    }
}

// 1 グループ = SW 区画の kShadowSwClustersPerGroup クラスタ(32 スレッドずつ)。起動の引数 = カリングの swDispatchArgs
// (影のカリングは swClustersPerGroup = kShadowSwClustersPerGroup で ceil(SW 担当の数 / 4) グループを書く)。
// 区画 = [counters[byte16], counters[byte8])(SW ラスタは単相だけ = byte8 は生存数・byte16 は HW 担当の数)。
// どのクラスタを SW にするかはカリングが 1 回だけ決めている(投影半径 < しきい値・Masked は常に HW)= ここで再判定しない
// (HW と SW で式がずれると穴か二重描画になる)。
// sub ごとにクラスタが違う = 資源の index は wave 内で一様と限らない(wave64 では 1 wave に 2 クラスタ)→ nonuniform のアクセサ。
// barrier を全スレッドが通るよう、無効な sub(区画の外・空・Masked)も return せず、頂点・三角形の数を 0 にして進む。
[numthreads(kShadowSwClustersPerGroup * kShadowSwThreadsPerCluster, 1, 1)]
[shader("compute")]
void CsShadowSwRaster(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint thread = groupThreadId.x;
    const uint sub = thread / kShadowSwThreadsPerCluster;
    const uint lane = thread % kShadowSwThreadsPerCluster;
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gShadowSw.countersSrv;
    const uint hwCount = counters.Load(16);
    const uint live = min(counters.Load(8), gShadowSw.visibleMeshletCapacity);
    const uint swCount = live > hwCount ? live - hwCount : 0u;
    const uint entry = FlatTiledGroupIndex(groupId) * kShadowSwClustersPerGroup + sub;
    // 無効な sub は区画の先頭(起動がある = SW 担当が 1 件以上 = 実在するエントリ)を読んで資源の index を有効に保つ。
    bool active = entry < swCount;
    const uint2 visible = LoadVisibleListEntry(gShadowSw.visibleListSrv, hwCount + (active ? entry : 0u));
    active = active && visible.y != kEmptyMeshlet;
    const MeshletInstanceRecord instance = LoadMeshletInstance(gShadowSw.instancesSrv, gShadowSw.meshesSrv, visible.x);
    ByteAddressBuffer meshletData = instance.MeshletData();
    const uint4 header = LoadMeshletHeader(meshletData, active ? visible.y : 0u);
    // Masked はバケット毎の HW の Masked 影 MS が描く。
    active = active && !MeshletSlotIsMasked(gShadowSw.slotsSrv, instance, header, gShadowSw.hasMaskedBuckets);
    const bool twoSided = MeshletSlotIsTwoSided(gShadowSw.slotsSrv, instance, header, gShadowSw.hasTwoSidedBuckets);
    const uint vertexCount = active ? MeshletVertexCount(header) : 0u;
    const uint triangleCount = active ? MeshletTriangleCount(header) : 0u;
    const int2 screenSize = int2(gShadowSw.outputWidth, gShadowSw.outputHeight);
    const uint vertexBase = sub * kMeshletMaxVertices;

    if (thread == 0)
    {
        if (gShadowSw.cascadeFitSrv != 0xFFFFFFFFu)
        {
            ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gShadowSw.cascadeFitSrv;
            const uint base = gShadowSw.cascadeFitOffsetBytes;
            gShadowSwClipCols[0] = asfloat(fit.Load4(base + 0));
            gShadowSwClipCols[1] = asfloat(fit.Load4(base + 16));
            gShadowSwClipCols[2] = asfloat(fit.Load4(base + 32));
            gShadowSwClipCols[3] = asfloat(fit.Load4(base + 48));
        }
        else
        {
            // mul(M, v) = M の列の線形結合(Slang の float4x4 は行で持つ = 列 j は M[i][j])。
            const float4x4 m = gShadowSw.viewProj;
            gShadowSwClipCols[0] = float4(m[0][0], m[1][0], m[2][0], m[3][0]);
            gShadowSwClipCols[1] = float4(m[0][1], m[1][1], m[2][1], m[3][1]);
            gShadowSwClipCols[2] = float4(m[0][2], m[1][2], m[2][2], m[3][2]);
            gShadowSwClipCols[3] = float4(m[0][3], m[1][3], m[2][3], m[3][3]);
        }
    }
    if (lane == 0)
    {
        gShadowSwSubFpMinX[sub] = 0x7FFFFFFF;
        gShadowSwSubFpMinY[sub] = 0x7FFFFFFF;
        gShadowSwSubFpMaxX[sub] = (int)0x80000000;
        gShadowSwSubFpMaxY[sub] = (int)0x80000000;
    }
    GroupMemoryBarrierWithGroupSync();

    ByteAddressBuffer vertices = instance.Vertices();
    int2 fpMin = int2(0x7FFFFFFF, 0x7FFFFFFF);
    int2 fpMax = int2((int)0x80000000, (int)0x80000000);
    for (uint v = lane; v < vertexCount; v += kShadowSwThreadsPerCluster)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, v);
        const float3 positionLocal = ApplyFoliageWind(instance, vertices, globalVertex,
            LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gShadowSw.windSrv, true);
        // 正射影(w = 1)なので near クリップは要らない(z < 0 はパンケーキングで 0 に潰れる = HW の depth clip 無しと同じ)。
        const float3 positionWorld = TransformPoint(instance, positionLocal);
        const float4 clip = gShadowSwClipCols[0] * positionWorld.x + gShadowSwClipCols[1] * positionWorld.y
            + gShadowSwClipCols[2] * positionWorld.z + gShadowSwClipCols[3];
        const ProjectedVertex projected = ProjectClip(clip, float2(screenSize));
        gShadowSwFp[vertexBase + v] = projected.fp;
        gShadowSwZ[vertexBase + v] = projected.z;
        fpMin = min(fpMin, projected.fp);
        fpMax = max(fpMax, projected.fp);
    }
    if (lane < vertexCount)
    {
        InterlockedMin(gShadowSwSubFpMinX[sub], fpMin.x);
        InterlockedMin(gShadowSwSubFpMinY[sub], fpMin.y);
        InterlockedMax(gShadowSwSubFpMaxX[sub], fpMax.x);
        InterlockedMax(gShadowSwSubFpMaxY[sub], fpMax.y);
    }
    GroupMemoryBarrierWithGroupSync();

    // クラスタの頂点の包む矩形(画素中心を含む範囲 = 三角形の矩形の和を含む)が触れるタイルに印を立てる。合成はこの印のタイルだけを
    // 描く(画素の被覆より広い = 安全側)。三角形ごとに立てると同じ uint へのアトミックが集中して遅い(Venice c01 で SW +0.17 ms)。
    RWByteAddressBuffer tileMarks = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.tileMarksUav;
    if (vertexCount > 0)
    {
        const int2 subFpMin = int2(gShadowSwSubFpMinX[sub], gShadowSwSubFpMinY[sub]);
        const int2 subFpMax = int2(gShadowSwSubFpMaxX[sub], gShadowSwSubFpMaxY[sub]);
        const int2 bbMin = max((subFpMin - 128 + 255) >> 8, int2(0, 0));
        const int2 bbMax = min((subFpMax - 128) >> 8, screenSize - 1);
        if (bbMin.x <= bbMax.x && bbMin.y <= bbMax.y)
        {
            const uint2 tileMin = uint2(bbMin) / kShadowSwTileSize;
            const uint2 tileMax = uint2(bbMax) / kShadowSwTileSize;
            const uint tilesWide = tileMax.x - tileMin.x + 1;
            const uint tileCount = tilesWide * (tileMax.y - tileMin.y + 1);
            for (uint t = lane; t < tileCount; t += kShadowSwThreadsPerCluster)
            {
                const uint tile = (tileMin.y + t / tilesWide) * gShadowSw.tilesX + tileMin.x + t % tilesWide;
                tileMarks.InterlockedOr((tile / 32) * 4, 1u << (tile % 32));
            }
        }
    }

    RWByteAddressBuffer depthBuffer = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.swDepthUav;
    const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
    for (uint t = lane; t < triangleCount; t += kShadowSwThreadsPerCluster)
    {
        const uint3 tri = vertexBase + LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, t, mirrored);
        ProjectedVertex v0;
        v0.fp = gShadowSwFp[tri.x];
        v0.z = gShadowSwZ[tri.x];
        ProjectedVertex v1;
        v1.fp = gShadowSwFp[tri.y];
        v1.z = gShadowSwZ[tri.y];
        ProjectedVertex v2;
        v2.fp = gShadowSwFp[tri.z];
        v2.z = gShadowSwZ[tri.z];
        RasterizeShadowTriangle(v0, v1, v2, twoSided, screenSize, depthBuffer);
    }
}

// ---- 一覧: 印の立ったタイルを詰めて、合成の DrawIndirect の引数を書く(1 グループ。読んだ印は 0 に戻す)。 ----
// 印の uint は 1 スレッド 1 個ずつ 1024 個単位で全部読む(解像度に依らない)。詰める位置はグループ内の排他プレフィックス和
// = 一覧の順序は決定的。SW が 0 件でも引数を書く(タイル数 0 = 合成は 1 枚も描かない)。
static const uint kShadowSwTileListThreads = 1024;
groupshared uint gShadowSwTileScan[kShadowSwTileListThreads];
groupshared uint gShadowSwTileBase;

[numthreads(kShadowSwTileListThreads, 1, 1)]
[shader("compute")]
void CsShadowSwTileList(uint3 groupThreadId : SV_GroupThreadID)
{
    const uint thread = groupThreadId.x;
    RWByteAddressBuffer marks = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.tileMarksUav;
    RWByteAddressBuffer list = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.tileListUav;
    const uint tileCount = gShadowSw.tilesX * gShadowSw.tilesY;
    const uint wordCount = (tileCount + 31) / 32;
    if (thread == 0)
    {
        gShadowSwTileBase = 0;
    }
    for (uint chunk = 0; chunk < wordCount; chunk += kShadowSwTileListThreads)
    {
        const uint wordIndex = chunk + thread;
        uint word = 0;
        if (wordIndex < wordCount)
        {
            word = marks.Load(wordIndex * 4);
            marks.Store(wordIndex * 4, 0u); // この uint を読む・消すのはこのスレッドだけ
        }
        const uint count = countbits(word);
        gShadowSwTileScan[thread] = count;
        GroupMemoryBarrierWithGroupSync();
        // 包含プレフィックス和(Hillis-Steele。wave の幅に依らない)。
        for (uint offset = 1; offset < kShadowSwTileListThreads; offset <<= 1)
        {
            const uint add = thread >= offset ? gShadowSwTileScan[thread - offset] : 0u;
            GroupMemoryBarrierWithGroupSync();
            gShadowSwTileScan[thread] += add;
            GroupMemoryBarrierWithGroupSync();
        }
        uint out = gShadowSwTileBase + gShadowSwTileScan[thread] - count;
        while (word != 0)
        {
            const uint bit = firstbitlow(word);
            word &= word - 1;
            list.Store(out * 4, wordIndex * 32 + bit);
            ++out;
        }
        GroupMemoryBarrierWithGroupSync();
        if (thread == kShadowSwTileListThreads - 1)
        {
            gShadowSwTileBase += gShadowSwTileScan[thread];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (thread == 0)
    {
        RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.mergeArgsUav;
        args.Store4(0, uint4(6, gShadowSwTileBase, 0, 0)); // DrawIndirect {頂点数, インスタンス数, 先頭頂点, 先頭インスタンス}
    }
}

// ---- 合成: 印の立ったタイルごとの四角形 + SV_Depth(深度テスト Less)。PS が SW 深度を読んだテクセルをクリア値へ戻す
//      (次のカスケード・次のフレームのために。全面クリアは要らない)。 ----
struct ShadowSwMergeVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
ShadowSwMergeVsOut VsShadowSwMerge(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer list = (DescriptorHandle<ByteAddressBuffer>)gShadowSw.tileListSrv;
    const uint tile = list.Load(instanceId * 4);
    const uint2 tileOrigin = uint2(tile % gShadowSw.tilesX, tile / gShadowSw.tilesX) * kShadowSwTileSize;
    // 2 三角形の角: (0,0) (1,0) (0,1) / (0,1) (1,0) (1,1)。画面の端のタイルはビューポートで切れる。
    const uint2 corner = uint2((vertexId == 1 || vertexId == 4 || vertexId == 5) ? 1u : 0u,
        (vertexId == 2 || vertexId == 3 || vertexId == 5) ? 1u : 0u);
    const float2 pixel = float2(tileOrigin + corner * kShadowSwTileSize);
    const float2 size = float2(gShadowSw.outputWidth, gShadowSw.outputHeight);
    ShadowSwMergeVsOut output;
    output.position = float4(pixel.x / size.x * 2.0 - 1.0, 1.0 - pixel.y / size.y * 2.0, 0.0, 1.0);
    return output;
}

[shader("pixel")]
float PsShadowSwMerge(ShadowSwMergeVsOut input) : SV_Depth
{
    const uint2 pixel = uint2(input.position.xy);
    RWByteAddressBuffer depth = (DescriptorHandle<RWByteAddressBuffer>)gShadowSw.swDepthUav;
    const uint address = (pixel.y * gShadowSw.outputWidth + pixel.x) * 4;
    const uint bits = depth.Load(address);
    if (bits >= kShadowSwClearDepthBits)
    {
        discard; // SW が何も書かなかった画素(クリア値のまま)
    }
    // 読んだ値を保持してから空に戻す(SV_Depth を書く PS は深度テストが PS の後 = テストに落ちる画素でも戻る)。
    depth.Store(address, kShadowSwClearDepthBits);
    return asfloat(bits);
}
