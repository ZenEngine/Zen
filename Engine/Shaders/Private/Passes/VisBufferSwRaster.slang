// VisBuffer ソフトウェアラスタ(Nanite 型)。小さいメッシュレット(サブピクセル三角形)を **コンピュートで**
// ラスタし、ピクセルごとに **64bit アトミック**(`InterlockedMax(depth<<32 | payload)`)でカバレッジ判定する。
// HW(メッシュシェーダ)と同じ payload エンコード `((slot<<7)|triangleIndex)+1` を、スクリーンサイズの
// 64bit バッファへ書く。後段の materialize パスが payload を R32_UINT VisBuffer へ、depth を D32 へ展開する
// (= 既存リゾルブは無改修。凍結契約を維持)。
//
// depth の pack: reverse-Z(near=1,far=0)の depth ビットを上位 32bit、payload を下位 32bit。asuint(depth) は
// depth>=0 で単調なので、`InterlockedMax` で最近サーフェス(depth ビット最大)が勝ち、同深度は payload で
// 決定的タイブレーク(= HW の決定的スロットと同じ「絵の決定性」)。
//
// 出典: [Karis 2021] "A Deep Dive into Nanite Virtualized Geometry"(SIGGRAPH Advances)= コンピュート
// SW ラスタ+64bit アトミック(depth<<32|payload)の構成。REAC 2025 Capcom スライド 32 も同構成
// (visibility=64bit アトミック・シャドウ=32bit 深度のみ)で実測 2.4 倍。

// データ契約(インスタンスレコード/メッシュレットヘッダ/可視リスト)は共有モジュールに一元化。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.FoliageFade; // 距離フェードのディザ
import ZnShaders.Scene.FoliageImpostor; // 八面体インポスタの頂点フック
// 純粋幾何関数(EdgeFixed/IsTopLeftEdge/ProjectClip/ClipTriangleNear/ProjectedVertex/kGuardBandPixels)は
// CPU 単体テスト可能にするため別モジュールへ分離(RendererTests が Slang CPU ターゲットで検証)。
import ZnShaders.Raster.VisBufferRasterMath;
import ZnShaders.Scene.MeshVertex;

struct VisBufferSwRasterConstants
{
    float4x4 viewProj;   // ジオメトリを clip へ(HW ラスタと同一)
    uint visibleListSrv; // raw: uint2 {instanceIndex, meshletIndex}(SW 用可視リスト)
    uint instancesSrv;   // MeshletInstanceGpu 配列(80B)raw SRV
    uint swVisBufferUav; // raw: width*height 個の uint64(depth<<32 | payload)
    uint outputWidth;

    uint outputHeight;
    uint slotClassSrv;      // ハイブリッド分類(uint/slot: 0=HW, 1=SW)。カリングが1回だけ判定して書いた結果
    uint useSlotClass;      // 1 = ハイブリッド(HW 担当スロットをスキップ)。0=全 SW
    uint visibleMeshletCapacity; // タイル化 dispatch の端数グループ判定(slot >= capacity = 空回り)

    float3 cameraPos;       // カメラ(インポスタのビルボード正対。Foliage.md M6)
    uint slotsSrv;          // スロットテーブル(8B {paramOffset, bucketWord})。masked スキップ用

    uint hasMaskedBuckets;  // 1 = masked バケットがある(masked スロットは SW では描かない = HW のマスク評価 PS が描く)
    uint hasTwoSidedBuckets; // 1 = TwoSided バケットがある(TwoSided スロットは背面三角形も巻き順を反転して描く)
    uint windSrv;           // 植生の風(FoliageWindGpu raw SRV。0xFFFFFFFF = 無し)
    uint impostorViewsPerAxis; // インポスタのアトラス分割(0 = 無し)

    // 1 = slot に counters[byte16](= HW 担当の数)を足す: カリングが密リストを [HW 担当][SW 担当] の 2 区画に詰めたとき、
    // SW 区画だけを起動する(グループ数 = SW 担当の数。MeshletRevision.md B4-a)。0 = 密リストの先頭から全数。
    uint slotBaseFromCounters;
    uint countersSrv;
    // 検証用: 1 = 全三角形を near クリップの経路(ClipTriangleNear → 投影)で処理する。投影済みの頂点を使う早道と
    // 結果がビット一致することをテストで比べるためのスイッチ(本番は常に 0)。
    uint forceClipPath;
    uint meshesSrv;         // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    // 検証用: 0xFFFFFFFF 以外 = 三角形を描いたループを数える raw UAV(byte 0 = スキャンライン版、byte 4 = 矩形版。面の向き・矩形の判定を
    // 通った三角形だけ)。テストがスキャンライン版が実際に選ばれたことを確かめる(結果の画はどちらの版でも同じなので画では見えない)。本番は常に 0xFFFFFFFF。
    uint testCountersUav;
    uint tileMarksUav; // 部分クリア用のタイル bitset。通常のラスタでは参照しない
    uint tilesX;
    uint tilesY;
    uint tileArgsUav; // byte 0 = clear DispatchIndirect、byte 16 = merge DrawIndirect
    uint tileMarkClustersPerGroup; // mark の起動引数を既存 SW dispatch と共有(wave 詰めなら 4)
    uint2 _pad0;
};
ConstantBuffer<VisBufferSwRasterConstants> gSwRaster : register(b2);

static const uint kSwTileSize = 32; // C++ の kVisBufferSwTileSize と同じ値

// 頂点の **clip 空間位置**(near クリップは透視除算前に行う必要があるので pre-divide を保持)。
// ProjectedVertex/EdgeFixed/IsTopLeftEdge/ProjectClip/ClipTriangleNear は VisBufferRasterMath へ分離済み。
groupshared float4 gClip[kMeshletMaxVertices];
// 頂点ごとに 1 回だけ投影した結果(near より奥の頂点だけ有効)。頂点は平均 6 枚前後の三角形に共有されるので、
// 三角形ごとに 3 頂点を投影し直すより除算と固定小数点化が減る。near より手前(d = w - z < 0)の頂点は gProjectedInside = 0 で、
// それを含む三角形だけ従来の near クリップの経路を通す(MeshletRevision.md B4-c)。
groupshared int2 gProjectedFp[kMeshletMaxVertices];
groupshared float gProjectedZ[kMeshletMaxVertices];
groupshared uint gProjectedInside[kMeshletMaxVertices];

// 画素 1 つを書く(距離フェードのディザ → 深度補間 → 64bit atomic)。矩形版とスキャンライン版で共通 = 同じ辺関数の値なら同じ結果。
// e = バイアス無しの辺関数(被覆の判定は呼び出し側)。
void WriteSwPixel(int x, int y, float3 e, float invArea, ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2,
    uint payload, uint fadeByte, RWByteAddressBuffer swVisBuffer)
{
    if (FoliageFadeDiscard(fadeByte, float2(x, y) + 0.5))
    {
        return;
    }
    // スクリーン線形バリセントリックで深度補間(z_ndc は screen 空間で線形)。負/負 = 正の重み・総和 1。
    // precise: fast-math のままだと DXC が式を (e·z の和)·invArea へ並べ替え、和の順が呼び出し側のループの形(矩形版 / スキャンライン版)で
    // 変わって深度のビットが食い違った(2026-10-15。DXIL で確認)。演算の順を書いたとおりに固定し、どちらの版でも同じ深度にする。
    precise float3 bary = e * invArea;
    precise float depth = bary.x * v0.z + bary.y * v1.z + bary.z * v2.z;

    const uint64_t packed = ((uint64_t)asuint(depth) << 32) | (uint64_t)payload;
    const uint pixelIndex = (uint(y) * gSwRaster.outputWidth + uint(x)) * 8;
    uint64_t original;
    swVisBuffer.InterlockedMax64(pixelIndex, packed, original);
}

// スキャンライン版を選ぶ三角形の x 幅(画素)。包む矩形の x 幅がこれ以上の三角形が wave にあれば、その wave はスキャンライン版で描く
// (Karis 2021 の講演の「x のループが 4 画素を超えたら」の条件)。
static const int kSwScanlineMinWidth = 5;

// 投影済みの三角形の包む矩形(画素中心を含む整数の画素の範囲・画面内へクランプ)。矩形版・スキャンライン版・wave の選択で共通。
// 算術右シフトは負値も floor 除算になるので (a+255)>>8 = ceil(a/256) が全域で成立する。
void SwTriangleBox(ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2, float2 screenSize, out int2 bbMin, out int2 bbMax)
{
    const int2 fpMin = min(min(v0.fp, v1.fp), v2.fp);
    const int2 fpMax = max(max(v0.fp, v1.fp), v2.fp);
    bbMin = max((fpMin - 128 + 255) >> 8, int2(0, 0));
    bbMax = min((fpMax - 128) >> 8, int2(screenSize) - 1);
}

// スキャンライン版で描ける三角形か(矩形に画素があり、x 幅が kSwScanlineMinWidth 以上、辺関数が int32 に収まる)。
// wave の選択(WaveActiveAnyTrue)の入力。分岐を作らないよう比較を uint の積で畳む(RenderPipeline.md §2-1-l の DXC の罠)。
uint SwTriangleWantsScanline(ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2, float2 screenSize)
{
    int2 bbMin;
    int2 bbMax;
    SwTriangleBox(v0, v1, v2, screenSize, bbMin, bbMax);
    const int2 span = max(max(v0.fp, v1.fp), v2.fp) - min(min(v0.fp, v1.fp), v2.fp);
    return uint(bbMax.x - bbMin.x + 1 >= kSwScanlineMinWidth) * uint(bbMin.y <= bbMax.y)
        * uint(span.x < kScanlineMaxSpanFp) * uint(span.y < kScanlineMaxSpanFp);
}

// 投影済みの三角形 1 枚をラスタする(面の向き・top-left 規則・深度補間・64bit atomic)。
// scanline = true なら、辺関数が int32 に収まる三角形を行ごとの x の区間で書く(VisBufferRasterMath の ScanlineRowSpan。
// 書く画素の集合と深度は矩形版と同じ = 結果の VisBuffer はバイト一致する)。wave の中で一様に選ぶ(呼び出し側)。
void RasterizeProjectedTriangle(ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2, bool twoSided,
    uint payload, uint fadeByte, float2 screenSize, RWByteAddressBuffer swVisBuffer, bool scanline = false)
{
    // スクリーン bbox: ピクセル中心(x*256+128)が頂点範囲に入る整数ピクセル範囲(画面内へクランプ)。
    // 算術右シフトは負値も floor 除算になるので (a+255)>>8 = ceil(a/256) が全域で成立する。
    // 面の向きより先に見る: 画素より小さい三角形の大半は画素中心を 1 つも含まず、ここで終わる(頂点の入れ替えで bbox は変わらない)。
    const int2 fpMin = min(min(v0.fp, v1.fp), v2.fp);
    const int2 fpMax = max(max(v0.fp, v1.fp), v2.fp);
    int2 bbMin;
    int2 bbMax;
    SwTriangleBox(v0, v1, v2, screenSize, bbMin, bbMax);
    if (bbMin.x > bbMax.x || bbMin.y > bbMax.y)
    {
        return; // 画素中心を 1 つも含まない・画面外
    }

    // 面の向き(HW は CullMode::Back)。スクリーンは Y 下向き + D3D 既定(前面 = 時計回り)なので、
    // **前面の符号付き面積は負**(実測で確定。HW が描く同じ三角形が SW でも残る符号)。退化(0)も捨てる。
    // 固定小数点の整数演算なので e0+e1+e2 == area2 が厳密に成り立つ(float の非対称誤差なし)。
    // 辺の差分が 2^15 未満(三角形の広がりが 128 画素未満)なら積は 2^30 未満 = 32bit で同じ値になる(SW 担当の小さいクラスタはほぼこれ)。
    const int2 span = fpMax - fpMin;
    int64_t area2;
    if (span.x < 32768 && span.y < 32768)
    {
        const int2 d1 = v1.fp - v0.fp;
        const int2 d2 = v2.fp - v0.fp;
        area2 = (int64_t)(d1.x * d2.y - d1.y * d2.x);
    }
    else
    {
        area2 = EdgeFixed(v0.fp, v1.fp, v2.fp);
    }
    if (area2 > 0 && twoSided)
    {
        // TwoSided の背面: 頂点 1↔2 を入れ替えて前面と同じ符号にする(以降のエッジ規則は不変。
        // バリセントリックは頂点順に紐づくので v1/v2 の入替に追従する = 属性復元も正しい)。
        const ProjectedVertex swap = v1;
        v1 = v2;
        v2 = swap;
        area2 = -area2;
    }
    if (area2 >= 0)
    {
        return; // 背面 or 退化(面積 0)
    }
    const float invArea = 1.0 / (float)area2; // 負

    const bool useScanline = scanline && span.x < kScanlineMaxSpanFp && span.y < kScanlineMaxSpanFp;
    if (gSwRaster.testCountersUav != 0xFFFFFFFFu)
    {
        RWByteAddressBuffer testCounters = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.testCountersUav;
        uint previous;
        testCounters.InterlockedAdd(useScanline ? 0u : 4u, 1u, previous);
    }
    if (useScanline)
    {
        // スキャンライン版: 行ごとに 3 辺の不等式から x の区間を解き、区間の画素だけを書く。区間の中の辺関数は左端の値に
        // stepX を足していく(整数 = 矩形版の EdgeFixed と同じ値。float への変換は int32 / int64 で同じ値 = 正確に丸める)。
        ScanlineEdges s = SetupScanlineEdges(v0, v1, v2, bbMin);
        const int width = bbMax.x - bbMin.x + 1;
        for (int y = bbMin.y; y <= bbMax.y; ++y)
        {
            const int2 run = ScanlineRowSpan(s, width);
            int3 e = s.rowStart + s.stepX * run.x;
            for (int k = run.x; k <= run.y; ++k)
            {
                WriteSwPixel(bbMin.x + k, y, float3(e), invArea, v0, v1, v2, payload, fadeByte, swVisBuffer);
                e += s.stepX;
            }
            s.rowStart += s.stepY;
        }
        return;
    }

    // top-left 規則のバイアス: top/left エッジは e==0(エッジ上のピクセル中心)を含め、
    // right/bottom は除外(bias=1 で e<=-1 すなわち e<0 のみ)。共有エッジのピクセルが
    // 必ずちょうど一方の三角形に入る = watertight(HW と同じ規則)。
    const int64_t bias0 = IsTopLeftEdge(v1.fp, v2.fp) ? 0 : 1;
    const int64_t bias1 = IsTopLeftEdge(v2.fp, v0.fp) ? 0 : 1;
    const int64_t bias2 = IsTopLeftEdge(v0.fp, v1.fp) ? 0 : 1;

    for (int y = bbMin.y; y <= bbMax.y; ++y)
    {
        for (int x = bbMin.x; x <= bbMax.x; ++x)
        {
            const int2 p = int2(x, y) * 256 + 128; // ピクセル中心(24.8)
            // エッジ関数(前面は area<0 なので内側 = 3 辺非正、top-left バイアス込み)。
            const int64_t e0 = EdgeFixed(v1.fp, v2.fp, p);
            const int64_t e1 = EdgeFixed(v2.fp, v0.fp, p);
            const int64_t e2 = EdgeFixed(v0.fp, v1.fp, p);
            if (e0 + bias0 > 0 || e1 + bias1 > 0 || e2 + bias2 > 0)
            {
                continue;
            }
            // バイアス無しの e を使う(バイアスは被覆判定のみ)。
            WriteSwPixel(x, y, float3((float)e0, (float)e1, (float)e2), invArea, v0, v1, v2, payload, fadeByte, swVisBuffer);
        }
    }
}

// 64bit SW VisBuffer を 0 クリア(depth=far, payload=invalid)。SW ラスタ前に走らせる。
// 1 スレッド = 1 ピクセル(8 バイト)。gSwRaster.outputWidth/Height を使う。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferSwClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // 2D タイル化 dispatch(65535 上限対策)。4K はピクセル数/64 = 129,600 グループで 1D の上限を超える。
    const uint pixel = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    const uint total = gSwRaster.outputWidth * gSwRaster.outputHeight;
    if (pixel >= total)
    {
        return;
    }
    RWByteAddressBuffer swVisBuffer = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.swVisBufferUav;
    swVisBuffer.Store2(pixel * 8, uint2(0, 0));
}

// 小さい bitset と間接引数だけを初期化する。SW が空なら、画面サイズのクリアと合成は起動しない。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferSwTileInit(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint thread = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    const uint tileCount = gSwRaster.tilesX * gSwRaster.tilesY;
    if (gSwRaster.tileMarksUav != 0xFFFFFFFFu && thread < (tileCount + 31) / 32)
    {
        RWByteAddressBuffer marks = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.tileMarksUav;
        marks.Store(thread * 4, 0u);
    }
    if (thread == 0)
    {
        uint count = gSwRaster.visibleMeshletCapacity;
        if (gSwRaster.slotBaseFromCounters != 0)
        {
            ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gSwRaster.countersSrv;
            const uint total = counters.Load(8);
            const uint hw = counters.Load(16);
            count = total > hw ? total - hw : 0u;
        }
        const uint groups = count != 0 ? tileCount : 0u;
        RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.tileArgsUav;
        args.Store3(0, uint3(min(groups, kDispatchTileWidth), max((groups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1u), 1));
        args.Store4(16, uint4(6, groups, 0, 0));
    }
}

// 1 グループ = 1 タイル。印のないグループは書かず、印のあるタイルを 64 スレッドで分担する。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferSwTileClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint tile = FlatTiledGroupIndex(groupId);
    if (tile >= gSwRaster.tilesX * gSwRaster.tilesY) { return; }
    ByteAddressBuffer marks = (DescriptorHandle<ByteAddressBuffer>)gSwRaster.tileMarksUav;
    if ((marks.Load((tile / 32) * 4) & (1u << (tile % 32))) == 0) { return; }
    RWByteAddressBuffer pixels = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.swVisBufferUav;
    const uint2 origin = uint2(tile % gSwRaster.tilesX, tile / gSwRaster.tilesX) * kSwTileSize;
    for (uint local = gtid.x; local < kSwTileSize * kSwTileSize; local += 64)
    {
        const uint2 pixel = origin + uint2(local % kSwTileSize, local / kSwTileSize);
        if (pixel.x < gSwRaster.outputWidth && pixel.y < gSwRaster.outputHeight)
        {
            pixels.Store2((pixel.y * gSwRaster.outputWidth + pixel.x) * 8, uint2(0, 0));
        }
    }
}

// 1 グループ = 1 メッシュレット。先頭 64 スレッドが頂点を投影(groupshared へ)、その後 128 スレッドで
// 三角形を round-robin ラスタ。
[numthreads(128, 1, 1)]
[shader("compute")]
void CsVisBufferSwRaster(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    SwRasterCluster(groupId, groupThreadId, false, false);
}

// スキャンライン版(r.VisBuffer.SwRaster.Scanline。Docs/Design/RenderPipeline.md §2-1-l)。上と同じ本体で、wave の中のどれかの三角形の
// x 幅が kSwScanlineMinWidth 以上なら、その wave は行ごとの x の区間で書く(それ以外の wave は矩形版)。結果は上とバイト一致する。
// 別のエントリにするのは、使わない側のループのレジスタを矩形版の PSO に載せないため。
[numthreads(128, 1, 1)]
[shader("compute")]
void CsVisBufferSwRasterScanline(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    SwRasterCluster(groupId, groupThreadId, true, false);
}

[numthreads(128, 1, 1)]
[shader("compute")]
void CsVisBufferSwTileMark(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint first = FlatTiledGroupIndex(groupId) * gSwRaster.tileMarkClustersPerGroup;
    for (uint sub = 0; sub < gSwRaster.tileMarkClustersPerGroup; ++sub)
    {
        SwRasterCluster(uint3(first + sub, 0, 0), groupThreadId, false, true);
    }
}

groupshared uint2 gSwMarkTileMin;
groupshared uint gSwMarkTileWidth;
groupshared uint gSwMarkTileCount;

void SwRasterCluster(uint3 groupId, uint3 groupThreadId, bool scanlineKernel, bool markOnly)
{
    // 2D タイル化 dispatch(65535 上限対策)。端数グループ(slot >= capacity)は空回り。
    uint slotBase = 0;
    if (gSwRaster.slotBaseFromCounters != 0)
    {
        ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gSwRaster.countersSrv;
        slotBase = counters.Load(16);
        // mark は wave 詰めの端数も処理するので、有効な SW 区画の末尾で止める。
        if (markOnly && slotBase + FlatTiledGroupIndex(groupId) >= counters.Load(8)) { return; }
    }
    const uint slot = slotBase + FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    if (slot >= gSwRaster.visibleMeshletCapacity)
    {
        return;
    }

    const uint2 visible = LoadVisibleListEntry(gSwRaster.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return; // メッシュレット単位でカリング済みのスロット
    }

    // ハイブリッド分類はカリング(CsMeshletCull)が1回だけ判定した結果を読む(HW 担当スロットをスキップ)。
    // ラスタ側での再計算は FMA 契約の差で HW と食い違う(穴/二重描画)ため禁止。
    if (gSwRaster.useSlotClass != 0 && !MeshletSlotIsSw(gSwRaster.slotClassSrv, slot))
    {
        return; // 大クラスタ(HW 担当)
    }

    const MeshletInstanceRecord instance = LoadMeshletInstance(gSwRaster.instancesSrv, gSwRaster.meshesSrv, visible.x);
    ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
    const uint4 header = LoadMeshletHeader(meshletData, visible.y);

    // Masked スロットは SW では描かない(マスク評価はラスタ PS の契約 = CS では discard 不可)。
    // 全 SW モードでも masked だけは HW のバケット毎 dispatch が描く(hybrid はカリングの分類が
    // 既に HW へ倒しているので二重には来ない)。
    // 多材質クラスタ(MeshletMultiMaterialClusters.md R5)は Masked / TwoSided を三角形ごとに決める(クラスタ単位で飛ばすと全 SW モードで
    // 混在クラスタの不透明の範囲が誰にも描かれない)。単一材質は今と同じクラスタ一様の判定。
    const bool multiMaterial = MeshletIsMultiMaterial(header);
    const bool needsSlot = gSwRaster.hasMaskedBuckets != 0 || gSwRaster.hasTwoSidedBuckets != 0;
    if (!multiMaterial && MeshletAnySlotIsMasked(gSwRaster.slotsSrv, meshletData, instance, header, gSwRaster.hasMaskedBuckets))
    {
        return;
    }
    // TwoSided(Foliage.md M1): 背面三角形も描く(HW 側は cull None の別 dispatch)。
    const bool clusterTwoSided = !multiMaterial
        && MeshletAnySlotIsTwoSided(gSwRaster.slotsSrv, meshletData, instance, header, gSwRaster.hasTwoSidedBuckets);
    // 距離フェード(GPU 生成の植生): 画素ごとにディザで捨てる(HW の PS discard と同じ IGN 規則)。
    const uint fadeByte = FoliageFadeByte(instance.flags);
    const uint vertexCount = MeshletVertexCount(header);
    const uint triangleCount = MeshletTriangleCount(header);

    const float2 screenSize = float2(gSwRaster.outputWidth, gSwRaster.outputHeight);

    // ---- 頂点を **clip 空間**のまま groupshared へ(near クリップは透視除算前に行う)。 ----
    // 頂点は最大 kMeshletMaxVertices(cook は 255 まで)なので 128 スレッドで 2 周する(MeshletCookQuality.md §114.12)。
    for (uint vertexIndex = thread; vertexIndex < vertexCount; vertexIndex += 128)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, vertexIndex);
        ByteAddressBuffer vertices = instance.VerticesGroupUniform();
        float2 impostorUv = float2(0.0, 0.0);
        const float3 positionLocal = ApplyImpostorVertexInstance(instance, gSwRaster.cameraPos, gSwRaster.impostorViewsPerAxis,
            ApplyFoliageWind(instance, vertices, globalVertex,
                LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gSwRaster.windSrv, true),
            impostorUv);
        const float4 clip = mul(gSwRaster.viewProj, float4(TransformPoint(instance, positionLocal), 1.0));
        gClip[vertexIndex] = clip;
        // near より奥(ClipTriangleNear の可視側と同じ条件 d = w - z >= 0)なら、ここで 1 回だけ投影しておく。
        const bool inside = (clip.w - clip.z) >= 0.0;
        gProjectedInside[vertexIndex] = inside ? 1u : 0u;
        if (inside)
        {
            const ProjectedVertex projected = ProjectClip(clip, screenSize);
            gProjectedFp[vertexIndex] = projected.fp;
            gProjectedZ[vertexIndex] = projected.z;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (markOnly)
    {
        if (thread == 0)
        {
            int2 fpMin = int2(2147483647, 2147483647);
            int2 fpMax = int2(-2147483647, -2147483647);
            bool fullScreen = gSwRaster.forceClipPath != 0;
            for (uint v = 0; v < vertexCount; ++v)
            {
                // near をまたぐ面の交点は元頂点の投影矩形では包めない場合がある。安全側へ倒す。
                if (gProjectedInside[v] == 0 || gClip[v].w <= 0.0 || !all(isfinite(gClip[v])))
                {
                    fullScreen = true;
                }
                else
                {
                    fpMin = min(fpMin, gProjectedFp[v]);
                    fpMax = max(fpMax, gProjectedFp[v]);
                }
            }
            if (vertexCount == 0) { fpMin = int2(0, 0); fpMax = int2(0, 0); }
            int2 bbMin = fullScreen ? int2(0, 0) : max((fpMin - 128 + 255) >> 8, int2(0, 0));
            int2 bbMax = fullScreen ? int2(screenSize) - 1 : min((fpMax - 128) >> 8, int2(screenSize) - 1);
            // 別 entry の最適化による投影の丸め差を 1 画素の安全余白で吸収する。
            // min は下端だけ、max は上端だけを制限し、画面から離れた矩形を端のタイルへ潰さない。
            // 画素中心を含まなかった細い矩形も丸め差で被覆しうるため、空判定は余白を足した後に行う。
            bbMin = max(bbMin - 1, int2(0, 0));
            bbMax = min(bbMax + 1, int2(screenSize) - 1);
            gSwMarkTileMin = uint2(0, 0);
            gSwMarkTileWidth = 0;
            gSwMarkTileCount = 0;
            if (vertexCount != 0 && all(bbMin <= bbMax))
            {
                gSwMarkTileMin = uint2(bbMin) / kSwTileSize;
                const uint2 tileMax = uint2(bbMax) / kSwTileSize;
                gSwMarkTileWidth = tileMax.x - gSwMarkTileMin.x + 1;
                gSwMarkTileCount = gSwMarkTileWidth * (tileMax.y - gSwMarkTileMin.y + 1);
            }
        }
        GroupMemoryBarrierWithGroupSync();
        RWByteAddressBuffer marks = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.tileMarksUav;
        for (uint t = thread; t < gSwMarkTileCount; t += 128)
        {
            const uint tile = (gSwMarkTileMin.y + t / gSwMarkTileWidth) * gSwRaster.tilesX
                + gSwMarkTileMin.x + t % gSwMarkTileWidth;
            marks.InterlockedOr((tile / 32) * 4, 1u << (tile % 32));
        }
        // 次の sub が頂点の共有メモリを上書きする前に、全スレッドの mark を終える。
        GroupMemoryBarrierWithGroupSync();
        return;
    }

    RWByteAddressBuffer swVisBuffer = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.swVisBufferUav;

    // ---- 三角形を round-robin でラスタ(128 スレッド)。 ----
    for (uint t = thread; t < triangleCount; t += 128)
    {
        // ミラー(負スケール)は巻き順が画面上で反転し面積符号の背面判定が逆になるため、
        // 頂点順を入れ替えて補正する(HW ラスタの巻き順反転と同じ扱い。入替はモジュール側)。
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, t, mirrored);
        const uint i0 = tri.x;
        const uint i1 = tri.y;
        const uint i2 = tri.z;

        const uint payload = ((slot << 7) | t) + 1;
        // 多材質クラスタの三角形ごとの Masked(描かない)/ TwoSided。描かない三角形も wave 演算(下の scanline)までは通す
        // (wave 演算の前に分岐を作らない = RenderPipeline.md §2-1-l の DXC の罠)。
        const uint triangleBucket = multiMaterial
            ? MeshletTriangleBucketWord(gSwRaster.slotsSrv, meshletData, instance, header, t, needsSlot) : 0u;
        const bool twoSided = multiMaterial
            ? (gSwRaster.hasTwoSidedBuckets != 0 && MeshletSlotBucketHasFlag(triangleBucket, kMeshletSlotBucketTwoSided)) : clusterTwoSided;
        const uint active = (multiMaterial && gSwRaster.hasMaskedBuckets != 0 && MeshletSlotBucketHasFlag(triangleBucket, kMeshletSlotBucketMasked))
            ? 0u : 1u;

        // 3 頂点とも near より奥(ほぼ全部)= 頂点フェーズで投影済みの値をそのまま使う。near クリップは「切れなし」のとき
        // 入力の 3 頂点をそのまま返すので、下の従来経路と同じ関数・同じ入力 = 結果はビット一致する。
        // 条件は短絡評価(&&)にしない: 下の wave 演算の前に分岐を作らない(RenderPipeline.md §2-1-l の DXC の罠)。
        const uint fast = active * uint(gSwRaster.forceClipPath == 0) * (gProjectedInside[i0] & gProjectedInside[i1] & gProjectedInside[i2]);
        ProjectedVertex v0;
        v0.fp = gProjectedFp[i0];
        v0.z = gProjectedZ[i0];
        ProjectedVertex v1;
        v1.fp = gProjectedFp[i1];
        v1.z = gProjectedZ[i1];
        ProjectedVertex v2;
        v2.fp = gProjectedFp[i2];
        v2.z = gProjectedZ[i2];
        // スキャンライン版のエントリだけ: wave の中のどれかの三角形の x 幅が kSwScanlineMinWidth 以上なら、wave ごと行の区間で書く
        // (Karis 2021。矩形を回すと幅のある三角形では最良でも半分の画素しか当たらない)。どちらでも結果は同じ。
        // near をまたぐ三角形(fast = 0。頂点の投影値は無効)は数えず、下の near クリップの経路で矩形版のまま描く。
        bool scanline = false;
        if (scanlineKernel)
        {
            scanline = WaveActiveAnyTrue(fast * SwTriangleWantsScanline(v0, v1, v2, screenSize) != 0);
        }
        if (fast != 0)
        {
            RasterizeProjectedTriangle(v0, v1, v2, twoSided, payload, fadeByte, screenSize, swVisBuffer, scanline);
            continue;
        }
        if (active == 0)
        {
            continue; // Masked の三角形(HW のバケット毎 dispatch が描く)
        }

        // **near 平面クリップ**(HW と違い SW は自前で切る)。またぐ三角形を捨てずに切ると穴が出ない。
        // 生き残る頂点は必ず near 以遠 = w に下限がつき、透視除算の巨大 ndc 爆発も同時に防ぐ。
        float4 poly[4];
        const int nv = ClipTriangleNear(gClip[i0], gClip[i1], gClip[i2], poly);

        // クリップ結果(3〜4頂点)を扇状に三角形化: (0, f+1, f+2)。
        [loop]
        for (int f = 0; f + 2 < nv; ++f)
        {
            RasterizeProjectedTriangle(ProjectClip(poly[0], screenSize), ProjectClip(poly[f + 1], screenSize),
                ProjectClip(poly[f + 2], screenSize), twoSided, payload, fadeByte, screenSize, swVisBuffer);
        }
    }
}

// ---- wave 詰め(r.VisBuffer.SwRaster.WavePack。Docs/Design/RenderPipeline.md §2-1-l) ----
// 上の CsVisBufferSwRaster は 1 グループ(128 スレッド)= 1 クラスタ・1 スレッド 1 三角形なので、三角形が 128 より少ない
// クラスタではレーンが遊び、同じクラスタの前処理(可視リスト → インスタンス → ヘッダ → スロット表)を 4 本の wave がそれぞれ
// 繰り返す。こちらは 1 グループ(64 スレッド)で kSwPackClustersPerGroup 個のクラスタを受け持ち、**wave の中で**複数クラスタの
// 頂点・三角形を通し番号に並べ直して全レーンへ配る(手法の出典: Brian Karis "Variable sized work" 2026。wave 内の仕事の再配分)。
// - 持ち主 = thread % kSwPackThreadsPerOwner == 0 のスレッド(クラスタ c = thread / kSwPackThreadsPerOwner)。持ち主だけが
//   前処理をして、仕事の数(頂点・三角形)と小さい状態(ヘッダ・スロット・ラスタのフラグ)をレジスタに持つ。wave のレーンの並びに
//   依らない(wave32 なら 1 wave に 2 クラスタ、wave64 なら 4、wave16 なら 1)。
// - 仕事の割り当て: 持ち主ごとの仕事の数の wave 内の包含プレフィックス和(WavePrefixSum)。1 つの wave の持ち主は高々
//   kSwPackClustersPerGroup 個なので、持ち主の包含和と状態をループの前に一度だけ WaveReadLaneAt(一様な lane)で全レーンへ配り、
//   通し番号 item の持ち主は包含和との比較(高々 3 回)で決める(仕事ごとに探索・シャッフルをしない = 1 三角形の仕事が小さくても
//   割り当ての手間が勝たない)。インスタンスのレコード(資源の参照を含む)だけは持ち主が groupshared へ置く。
// - 頂点: 投影済みの {固定小数点の位置, z}(12B)と near より奥の印(1 bit)をクラスタごとに groupshared へ置く(4 クラスタ 6KB。
//   clip 空間の位置(16B)も置くと 1 グループ 14KB 超で SM に載るグループが減り遅い)。near をまたぐ三角形(hybrid ではまず無い)は
//   同じ関数(PackedVertexClip)で 3 頂点の clip 位置を計算し直す(頂点の段で保存した値と同じ式・同じ入力 = テストで旧版と比べる)。
// - 詰めた後は 1 つの wave に別クラスタの仕事が混ざる = クラスタ由来の資源の index は wave 内で一様でない
//   → MeshletData() / Vertices()(nonuniform のアクセサ)。
// - ラスタ(RasterizeProjectedTriangle)・投影・near クリップ・payload は上と同じ関数。64bit の最大値アトミックは順序に
//   依らないので、結果の VisBuffer は上とバイト一致する(テスト MeshletVisBufferTest.SwRasterWavePack*)。
// - 対象はハイブリッドの 2 区画(SW 区画 = [counters[byte16], counters[byte8]))だけ。起動の引数はカリングが
//   ceil(SW 担当の数 / kSwPackClustersPerGroup) グループで書く(MeshletCullViewParams::swClustersPerGroup)。
// - barrier を全スレッドが通るよう、早期の return はしない(無効なクラスタは仕事の数 0)。
static const uint kSwPackThreads = 64;
static const uint kSwPackClustersPerGroup = 4; // C++ の kVisBufferSwPackClustersPerGroup(VisBufferSwRasterPass.h)と同じ値
static const uint kSwPackThreadsPerOwner = kSwPackThreads / kSwPackClustersPerGroup;
static const uint kSwPackVertexCapacity = kSwPackClustersPerGroup * kMeshletMaxVertices;

groupshared MeshletInstanceRecord gPackInstance[kSwPackClustersPerGroup];
groupshared int2 gPackProjectedFp[kSwPackVertexCapacity];
groupshared float gPackProjectedZ[kSwPackVertexCapacity];
groupshared uint gPackInsideBits[kSwPackVertexCapacity / 32]; // 頂点ごとの「near より奥」(1 bit)

// cond の成分を fill に置き換える(成分ごとの三項演算。select の引数の順を処理系に頼らない)。
uint4 ReplaceOwners(bool4 cond, uint fill, uint4 value)
{
    return uint4(cond.x ? fill : value.x, cond.y ? fill : value.y, cond.z ? fill : value.z, cond.w ? fill : value.w);
}

// wave の中の持ち主(高々 4 個)のレーン(レーン順)。存在しない番の持ち主は lane 0(読んでも使わない値を返す有効なレーン)。
// 一様な制御フローで、wave の全レーンがそろって呼ぶ。wave 演算は WaveActiveBallot 1 回だけで、引数に条件を含めない:
// 「持ち主なら自分のレーン、でなければ 0」を WaveActiveMax で取る形にしたら、DXC の最適化が条件の分岐の中へ wave 演算を
// 複製し、持ち主でないレーンが片側だけの結果(0)を受け取った(2026-10-15。旧版とのバイト一致のテストで検出)。
uint4 PackedOwnerLanes(bool owner, out uint ownerCount)
{
    uint4 bits = WaveActiveBallot(owner);
    ownerCount = min(countbits(bits.x) + countbits(bits.y) + countbits(bits.z) + countbits(bits.w), 4u);
    uint4 lanes = uint4(0, 0, 0, 0);
    [unroll]
    for (uint k = 0; k < 4; ++k)
    {
        // bits は wave 内で一様 = 分岐も一様。
        uint found = 0;
        if (bits.x != 0)
        {
            found = firstbitlow(bits.x);
            bits.x &= bits.x - 1;
        }
        else if (bits.y != 0)
        {
            found = 32 + firstbitlow(bits.y);
            bits.y &= bits.y - 1;
        }
        else if (bits.z != 0)
        {
            found = 64 + firstbitlow(bits.z);
            bits.z &= bits.z - 1;
        }
        else if (bits.w != 0)
        {
            found = 96 + firstbitlow(bits.w);
            bits.w &= bits.w - 1;
        }
        lanes[k] = found;
    }
    return lanes;
}

// 持ち主のレーンの値を全レーンへ(一様な lane の WaveReadLaneAt)。
uint4 ReadOwners(uint value, uint4 ownerLanes)
{
    return uint4(WaveReadLaneAt(value, ownerLanes.x), WaveReadLaneAt(value, ownerLanes.y),
        WaveReadLaneAt(value, ownerLanes.z), WaveReadLaneAt(value, ownerLanes.w));
}

// 持ち主の包含和(存在しない番は 0xFFFFFFFF)から、通し番号 item の持ち主の番。仕事 0 の持ち主は直前と同じ包含和なので飛ばされる。
uint PackedOwnerIndex(uint4 inclusive, uint item)
{
    return (item >= inclusive.x ? 1u : 0u) + (item >= inclusive.y ? 1u : 0u) + (item >= inclusive.z ? 1u : 0u);
}

uint PickOwner(uint4 values, uint index)
{
    return index == 0 ? values.x : (index == 1 ? values.y : (index == 2 ? values.z : values.w));
}

// 頂点 1 つの clip 空間の位置(植生の風・インポスタ・行列。上の CsVisBufferSwRaster の頂点の段と同じ式)。
float4 PackedVertexClip(MeshletInstanceRecord instance, uint vertexOffset, uint localVertex)
{
    const uint globalVertex = LoadMeshletGlobalVertex(instance.MeshletData(), instance.verticesOffsetBytes,
        uint4(0, vertexOffset, 0, 0), localVertex);
    ByteAddressBuffer vertices = instance.Vertices();
    float2 impostorUv = float2(0.0, 0.0);
    const float3 positionLocal = ApplyImpostorVertexInstance(instance, gSwRaster.cameraPos, gSwRaster.impostorViewsPerAxis,
        ApplyFoliageWind(instance, vertices, globalVertex,
            LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gSwRaster.windSrv, true),
        impostorUv);
    return mul(gSwRaster.viewProj, float4(TransformPoint(instance, positionLocal), 1.0));
}

static const uint kSwPackFlagTwoSided = 0x100; // ラスタのフラグ(持ち主のレジスタ): bit0..7 = 距離フェードのバイト
static const uint kSwPackFlagMirrored = 0x200;
static const uint kSwPackFlagMultiMaterial = 0x400; // 範囲表を持つ(三角形ごとに Masked / TwoSided を引く)

[numthreads(kSwPackThreads, 1, 1)]
[shader("compute")]
void CsVisBufferSwRasterPacked(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint thread = groupThreadId.x;
    // wave がグループより広い(128 レーン)なら、グループの外のレーンは非活性 = 周回の幅に入れない。
    const uint laneCount = min(WaveGetLaneCount(), kSwPackThreads);
    const uint lane = WaveGetLaneIndex();
    const bool owner = (thread % kSwPackThreadsPerOwner) == 0;
    const uint cluster = thread / kSwPackThreadsPerOwner;

    // SW 区画 = [HW 担当の数, 生存数)。区画の外(最後のグループの端数・2D タイル化の端数)は無効。
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gSwRaster.countersSrv;
    const uint hwCount = counters.Load(16);
    const uint live = min(counters.Load(8), gSwRaster.visibleMeshletCapacity);
    const uint swCount = live > hwCount ? live - hwCount : 0u;
    const uint entry = FlatTiledGroupIndex(groupId) * kSwPackClustersPerGroup + cluster;
    const uint slot = hwCount + entry;

    // ---- 前処理(持ち主だけ): 上の CsVisBufferSwRaster と同じ判定。 ----
    uint vertexCount = 0;
    uint triangleCount = 0;
    uint4 header = uint4(0, 0, 0, 0);
    uint rasterFlags = 0;
    if (owner && entry < swCount)
    {
        const uint2 visible = LoadVisibleListEntry(gSwRaster.visibleListSrv, slot);
        if (visible.y != kEmptyMeshlet && (gSwRaster.useSlotClass == 0 || MeshletSlotIsSw(gSwRaster.slotClassSrv, slot)))
        {
            const MeshletInstanceRecord instance = LoadMeshletInstance(gSwRaster.instancesSrv, gSwRaster.meshesSrv, visible.x);
            header = LoadMeshletHeader(instance.MeshletData(), visible.y);
            // 多材質クラスタは Masked / TwoSided を三角形ごと(下の三角形の段。R5)。単一材質はクラスタ一様(今と同じ)。
            const bool multiMaterial = MeshletIsMultiMaterial(header);
            if (multiMaterial || !MeshletAnySlotIsMasked(gSwRaster.slotsSrv, instance.MeshletData(), instance, header, gSwRaster.hasMaskedBuckets))
            {
                const bool twoSided = !multiMaterial
                    && MeshletAnySlotIsTwoSided(gSwRaster.slotsSrv, instance.MeshletData(), instance, header, gSwRaster.hasTwoSidedBuckets);
                const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
                rasterFlags = FoliageFadeByte(instance.flags) | (twoSided ? kSwPackFlagTwoSided : 0u)
                    | (mirrored ? kSwPackFlagMirrored : 0u) | (multiMaterial ? kSwPackFlagMultiMaterial : 0u);
                vertexCount = MeshletVertexCount(header);
                triangleCount = MeshletTriangleCount(header);
                gPackInstance[cluster] = instance;
            }
        }
    }
    if (owner)
    {
        for (uint w = 0; w < kMeshletMaxVertices / 32; ++w)
        {
            gPackInsideBits[cluster * (kMeshletMaxVertices / 32) + w] = 0;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // 持ち主の状態をループの前に全レーンへ配る(存在しない番の包含和は 0xFFFFFFFF = どの item もその番へ進まない)。
    uint ownerCount;
    const uint4 ownerLanes = PackedOwnerLanes(owner, ownerCount);
    const bool4 ownerMissing = uint4(0, 1, 2, 3) >= ownerCount;
    const uint4 ownerCluster = ReadOwners(cluster, ownerLanes);
    const uint4 ownerVertexOffset = ReadOwners(header.y, ownerLanes);
    const float2 screenSize = float2(gSwRaster.outputWidth, gSwRaster.outputHeight);

    // ---- 頂点: wave の持ち主のクラスタの頂点を通し番号に並べ、レーンへ詰めて変換・投影する。 ----
    {
        const uint vertexInclusive = WavePrefixSum(vertexCount) + vertexCount;
        const uint vertexTotal = WaveActiveSum(vertexCount);
        const uint4 ownerInclusive = ReplaceOwners(ownerMissing, 0xFFFFFFFFu,
            ReadOwners(vertexInclusive, ownerLanes));
        const uint4 ownerFirst = ReadOwners(vertexInclusive - vertexCount, ownerLanes);
        for (uint item = lane; item < vertexTotal; item += laneCount)
        {
            const uint index = PackedOwnerIndex(ownerInclusive, item);
            const uint c = PickOwner(ownerCluster, index);
            const uint v = item - PickOwner(ownerFirst, index);
            const float4 clip = PackedVertexClip(gPackInstance[c], PickOwner(ownerVertexOffset, index), v);
            const uint packedIndex = c * kMeshletMaxVertices + v;
            // near より奥(ClipTriangleNear の可視側と同じ条件 d = w - z >= 0)なら、ここで 1 回だけ投影しておく。
            if ((clip.w - clip.z) >= 0.0)
            {
                const ProjectedVertex projected = ProjectClip(clip, screenSize);
                gPackProjectedFp[packedIndex] = projected.fp;
                gPackProjectedZ[packedIndex] = projected.z;
                InterlockedOr(gPackInsideBits[packedIndex / 32], 1u << (packedIndex % 32));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // ---- 三角形: 同じく通し番号に並べてレーンへ詰め、上と同じ規則でラスタする。 ----
    RWByteAddressBuffer swVisBuffer = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.swVisBufferUav;
    const uint triangleInclusive = WavePrefixSum(triangleCount) + triangleCount;
    const uint triangleTotal = WaveActiveSum(triangleCount);
    const uint4 ownerInclusive = ReplaceOwners(ownerMissing, 0xFFFFFFFFu,
        ReadOwners(triangleInclusive, ownerLanes));
    const uint4 ownerFirst = ReadOwners(triangleInclusive - triangleCount, ownerLanes);
    const uint4 ownerTriangleOffset = ReadOwners(header.z, ownerLanes);
    const uint4 ownerSlot = ReadOwners(slot, ownerLanes);
    const uint4 ownerFlags = ReadOwners(rasterFlags, ownerLanes);
    const uint4 ownerCounts = ReadOwners(header.w, ownerLanes);
    const bool needsSlot = gSwRaster.hasMaskedBuckets != 0 || gSwRaster.hasTwoSidedBuckets != 0;
    for (uint item = lane; item < triangleTotal; item += laneCount)
    {
        const uint index = PackedOwnerIndex(ownerInclusive, item);
        const uint c = PickOwner(ownerCluster, index);
        const uint t = item - PickOwner(ownerFirst, index);
        const uint flags = PickOwner(ownerFlags, index);
        const bool mirrored = (flags & kSwPackFlagMirrored) != 0;
        bool twoSided = (flags & kSwPackFlagTwoSided) != 0;
        const uint fadeByte = flags & 0xFF;
        const MeshletInstanceRecord instance = gPackInstance[c];
        if ((flags & kSwPackFlagMultiMaterial) != 0)
        {
            // 多材質クラスタの三角形ごとの Masked(描かない)/ TwoSided(このループに wave 演算は無い)。
            const uint bucketWord = MeshletTriangleBucketWord(gSwRaster.slotsSrv, instance.MeshletData(), instance,
                uint4(0, 0, PickOwner(ownerTriangleOffset, index), PickOwner(ownerCounts, index)), t, needsSlot);
            if (gSwRaster.hasMaskedBuckets != 0 && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked))
            {
                continue;
            }
            twoSided = gSwRaster.hasTwoSidedBuckets != 0 && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketTwoSided);
        }
        const uint3 local = LoadMeshletTriangle(instance.MeshletData(), instance.trianglesOffsetBytes,
            uint4(0, 0, PickOwner(ownerTriangleOffset, index), 0), t, mirrored);
        const uint3 tri = c * kMeshletMaxVertices + local;
        const uint payload = ((PickOwner(ownerSlot, index) << 7) | t) + 1;
        const uint inside0 = (gPackInsideBits[tri.x / 32] >> (tri.x % 32)) & 1u;
        const uint inside1 = (gPackInsideBits[tri.y / 32] >> (tri.y % 32)) & 1u;
        const uint inside2 = (gPackInsideBits[tri.z / 32] >> (tri.z % 32)) & 1u;

        if (gSwRaster.forceClipPath == 0 && (inside0 & inside1 & inside2) != 0)
        {
            ProjectedVertex v0;
            v0.fp = gPackProjectedFp[tri.x];
            v0.z = gPackProjectedZ[tri.x];
            ProjectedVertex v1;
            v1.fp = gPackProjectedFp[tri.y];
            v1.z = gPackProjectedZ[tri.y];
            ProjectedVertex v2;
            v2.fp = gPackProjectedFp[tri.z];
            v2.z = gPackProjectedZ[tri.z];
            RasterizeProjectedTriangle(v0, v1, v2, twoSided, payload, fadeByte, screenSize, swVisBuffer);
        }
        else
        {
            // near 平面クリップ(上と同じ)。clip 位置は保存していないので、頂点の段と同じ関数で計算し直す。
            const uint vertexOffset = PickOwner(ownerVertexOffset, index);
            float4 poly[4];
            const int nv = ClipTriangleNear(PackedVertexClip(instance, vertexOffset, local.x),
                PackedVertexClip(instance, vertexOffset, local.y), PackedVertexClip(instance, vertexOffset, local.z), poly);
            [loop]
            for (int f = 0; f + 2 < nv; ++f)
            {
                RasterizeProjectedTriangle(ProjectClip(poly[0], screenSize), ProjectClip(poly[f + 1], screenSize),
                    ProjectClip(poly[f + 2], screenSize), twoSided, payload, fadeByte, screenSize, swVisBuffer);
            }
        }
    }
}
