// 髪(ストランド)のラスタ: タイル単位の書き込み型 + 画素ごとの層(Docs/Design/StrandHair.md §4.3〜§4.5 / §13.2)。エンジン専用。
//
// 入力 = 画面へ投影済みの線分(HairScreenSegment)と、点ごとの色(頂点ごとの照明の結果)。段:
//   1. CsHairTileClear    : タイルの度数表・カーソル・統計のクリア
//   2. CsHairTileCount    : 線分 1 本 = 1 スレッド。掛かるタイル(16×16 画素)ごとに、ストランド乱数の 8 階級で件数を足す
//   3. CsHairBudgetTile   : タイルごとに「残す割合」の段(g = 2^-段)を決め、全体の上限のために段ごとの合計を集める
//   4. CsHairBudgetGlobal : 全タイル共通の段の下限を決める(合計が線分番号バッファに収まる最小の段)
//   5. CsHairTileAllocate : 段を確定し、タイルごとに線分番号バッファの領域を取る(アトミックな加算)
//   6. CsHairTileWrite    : 採用した線分(階級 ≥ 段)の番号を書く(数えた集合 = 書く集合)
//   7. CsHairRaster       : タイル 1 つ = スレッドグループ 1 つ(256 スレッド)。線分 256 本ずつの周回で、線分ごとの走査歩数の
//                           前置和を取り、歩数の総和を 256 スレッドへ均等に割って(線分の途中から引き継ぐ)、覆う画素の断片
//                           (深度・透過率・色)を**グループ共有メモリの層**へ挿入し、最後に画素ごとに手前から合成する
//      CsHairRaster32     : 同じ段の、64bit のアトミックが使えない機種向け(層は鍵だけを持ち、色と被覆は合成で計算し直す)
//      手前からの打ち切り : タイルの線分を「近い方の端の視点距離」の升(8 枚)で並べ替え、256 本ずつの周回で書く。周回ごとに
//                           タイルの全画素の透過率がしきい値(transmittanceCutoff)を下回っていれば残りを飛ばす(統計に出す)。
//                           升の中は順不同(層が並べ替える)ので、誤差は 1 升の幅 + 線分の奥行き差。
//
// 層(Multi-Layer Alpha Blending。Salvi & Vaidyanathan 2014。持ち方は RE ENGINE の公開講演 = CAPCOM RE:2023 と同じ形):
//   1 画素 kHairLayerCount 層、1 層 64bit = 深度の鍵 16bit(上位。手前ほど大きい)| 透過率 16bit | 色 R11G11B10F(α 乗算済み)。
//   挿入は 64bit の InterlockedMax のはじき出し(層 0 から順に「大きい方を残し、小さい方を次の層へ持っていく」)。
//   値の全体が比較されるので、同じ断片の集合なら挿入の順に依らず同じ並びになる。
//   手前から kHairLayerCount − 1 個までは順序を保つ。あふれた断片は最後の層へ比較交換のループで**順序に依らない形**で混ぜる:
//   色 = α 乗算済みの色の和、透過率 = 積、不透明度の和(鍵の 16bit の代わりに半精度で持つ)。合成のとき、色の和に
//   (1 − 透過率)/ 不透明度の和 を掛けて明るさを正す(互いの遮りを無視した平均。到着順で結果が変わらない = ちらつかない)。
//   層は画面全体のバッファを持たない(タイルのスレッドグループの中だけ)。
//
// 被覆 = 画素の正方形と線分の帯の重なり面積:
//   - 線分の内側: 幅方向の厳密な式(正方形を線分の法線へ射影した台形の累積)。画素は「中心の射影 t が 0 ≤ t < 1 に入る線分」
//     1 本にだけ属する(継ぎ目で二重に数えない)。
//   - ストランドの端(根・先)に掛かる画素: 正方形を帯の両側と端面で切った多角形の面積(厳密)。
//   - 折れ曲がりの外側(どちらの線分でも t が範囲外になる扇形): 手前(根側)の線分に属させ、継ぎ目の頂点までの距離で求める(丸い継ぎ手)。
//
// 予算: 件数が上限を超えるタイル / フレームは、ストランド乱数で本数を間引き(残す割合 g)、残した毛の被覆を 1/g 倍する(上限 1)。
// 最小の g でも収まらなければ、そのタイル(全体の上限なら全タイル)を空にする。どちらも統計に出す(黙って進まない)。
//
// 出力: HairColor(rgb = α 乗算済みの色の合成 / a = 累積透過率)と HairDepth(手前から累積被覆が 0.5 を超えた層の視点距離。
// 超えない画素は 0)。速度は合成(Passes/HairComposite.slang)が HairDepth から作る。
// 太い毛(幅 ≥ thickWidth)はハードウェア経路(Passes/HairThick.slang)が描くので、ここでは捨てる。奥行きの升(手前からの打ち切り)は未。
import ZnShaders.Core.Math;

// 画面へ投影した線分(32B。C++ の HairScreenSegment と同じ並び)。
struct HairScreenSegment
{
    float2 p0;       // 端点(画素座標。画素中心 = 整数 + 0.5)
    float2 p1;
    float z0;        // 端点の視点距離(正。奥ほど大きい)
    float z1;
    float width;     // 幅(画素)
    uint packed;     // bit0..21 = 根側の点の番号(色バッファの添字。先側 = +1)/ bit22 = ストランドの根の線分 /
                     // bit23 = 先の線分 / bit24..31 = ストランド乱数(8bit。本数の間引き)
};
static const uint kHairSegmentStride = 32;
static const uint kHairColorStride = 16; // 点ごとの色(float4)
static const uint kHairSegmentPointMask = 0x3FFFFFu;
static const uint kHairSegmentRoot = 1u << 22;
static const uint kHairSegmentTip = 1u << 23;

static const uint kHairTileSize = 16;
static const uint kHairTilePixels = kHairTileSize * kHairTileSize;
static const uint kHairLayerCount = 8;
static const uint kHairLevelCount = 8;          // 残す割合の段(g = 1, 1/2, …, 1/128)
static const uint kHairLevelEmpty = 0xFFu;      // そのタイル(または全タイル)は採用集合が空
// 統計・共有カウンタ(uint × 16)。
static const uint kHairStatEntryCursor = 0;     // 線分番号バッファの割り当て済み件数(= 書いた件数)
static const uint kHairStatEmptyTiles = 1;      // 最小の割合でも収まらず空にしたタイルの数
static const uint kHairStatReducedTiles = 2;    // 残す割合 < 1 になったタイルの数
static const uint kHairStatGlobalLevel = 3;     // 確定した全タイル共通の段の下限(kHairLevelEmpty = 全タイル空)
static const uint kHairStatLevelTotal = 4;      // [4..11] 全タイル共通の段の下限を J にしたときの合計件数
static const uint kHairStatEarlyOutTiles = 12;  // 手前からの打ち切りで残りの升を飛ばしたタイルの数
static const uint kHairStatCount = 16;
static const uint kHairNoOffset = 0xFFFFFFFFu;
// 折れ曲がりの外側の扇形(丸い継ぎ手)を描く最小の面積(画素²)。扇形の面積 ≈ 幅² × 曲がり角 / 2 で、細い毛(幅 < 1 画素)では
// 見た目に出ない大きさになる(幅 0.6 px・15° で 0.05 画素²)。これより小さい継ぎ目は扇形を飛ばす(走査範囲の広げと次の線分の判定を省く)。
static const float kHairJointMinArea = 0.02;

struct HairRasterConstants
{
    uint segmentsSrv;       // raw: HairScreenSegment[]
    uint segmentCount;
    uint width;
    uint height;

    uint tilesX;
    uint tilesY;
    uint maxEntries;        // 線分番号バッファの件数の上限
    uint maxTileEntries;    // 1 タイルの件数の上限

    uint histogramUav;      // RW raw: uint[tile * 8 + 階級]
    uint tileLevelUav;      // RW raw: uint[tile](タイルの段。割り当て後は確定した段。kHairLevelEmpty = 空)
    uint tileCountUav;      // RW raw: uint[tile](確定した段でのタイルの件数)
    uint tileOffsetUav;     // RW raw: uint[tile](線分番号バッファの中の先頭。kHairNoOffset = 描かない)

    uint tileCursorUav;     // RW raw: uint[tile](書き込みのカーソル)
    uint entriesUav;        // RW raw: uint[](線分番号)
    uint statsUav;          // RW raw: uint[kHairStatCount]
    uint colorsSrv;         // raw: float4[](点ごとの色。無効 = 白)

    uint depthSrv;          // Texture2D<float>(不透明の深度。reverse-Z。無効 = 深度判定なし)
    float depthLinearizeMul; // viewZ = mul / (add − depth)
    float depthLinearizeAdd;
    float depthCoverage;    // 手前からの累積被覆がこれを超えた層の深度を HairDepth へ書く(既定 0.5)

    float keyNear;          // 深度の鍵の範囲(対数。範囲外は端へ寄せる)
    float keyInvLogRange;   // 1 / log(keyFar / keyNear)
    uint outputUav;         // RWTexture2D<float4>(HairColor)
    uint depthOutputUav;    // RWTexture2D<float>(HairDepth。視点距離。0 = 書かない)

    float thickWidth;       // これ以上の幅(画素)の線分はハードウェア経路が描く = ここでは捨てる(0 = 捨てない)
    uint experimentFlags;   // 計測の切り分け用(kHairExperiment*。製品の既定は 0)
    float lodKeep;          // 本数 LOD で残したストランドの割合(投影が乱数 ≥ lodKeep のストランドを落とす)。被覆を 1/lodKeep 倍する
    float transmittanceCutoff; // 手前からの打ち切り: 画素の透過率がこれを下回ったら、その画素の奥の断片を捨てる(0 = 捨てない)

    uint sortedEntriesUav;  // RW raw: uint[](タイルごとに奥行き順へ並べ替えた線分番号。entries と同じ大きさ・同じ領域割り)
    uint _pad3;
    uint _pad4;
    uint _pad5;
};

// 計測の切り分け(どこで時間を払っているかを 1 つずつ外して測る。HairRasterPassTest.DISABLED_FirstMeasurement)。
// 見た目を変えるものなので製品では使わない(既定 0)。
static const uint kHairExperimentNoEndCaps = 1u << 0;    // 端の厳密な面積と丸い継ぎ手を使わない(帯の式だけ。次の線分も読まない)
static const uint kHairExperimentTightReach = 1u << 1;   // 走査する画素の範囲を帯の幅ぴったりに締める(端・継ぎ目のための広げ幅なし)
static const uint kHairExperimentExactTile = 1u << 2;    // タイルの判定を帯の矩形との分離軸判定にする(タイル中心からの距離ではなく)
static const uint kHairExperimentWuLine = 1u << 3;
static const uint kHairExperimentNoJoints = 1u << 4;     // 丸い継ぎ手だけを使わない(端の厳密な面積は残す)       // 被覆を 1 歩 2 画素の線形の重み(Wu のアンチエイリアス線)で近似する
ConstantBuffer<HairRasterConstants> gHair : register(b2);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

HairScreenSegment LoadSegment(uint index)
{
    ByteAddressBuffer segments = (DescriptorHandle<ByteAddressBuffer>)gHair.segmentsSrv;
    return segments.Load<HairScreenSegment>(index * kHairSegmentStride);
}

// ストランド乱数(8bit)→ 階級(0..7)。階級 c の線分は、段 0..c(g = 1 … 2^-c)で採用される(乱数 < 256 >> 段)。
uint LevelClassOfSegment(HairScreenSegment s)
{
    const uint random = s.packed >> 24;
    uint c = 0;
    for (uint level = 1; level < kHairLevelCount; ++level)
    {
        if (random < (256u >> level))
        {
            c = level;
        }
    }
    return c;
}

// ---- タイルへの振り分け ----
// 線分が掛かるタイルの範囲(幅の半分 + 画素の半対角ぶん広げた外接矩形。画面外は切る)。空なら false。
bool SegmentTileBounds(HairScreenSegment s, out int2 tileMin, out int2 tileMax)
{
    tileMin = int2(0, 0);
    tileMax = int2(-1, -1);
    const float2 axis = s.p1 - s.p0;
    if (dot(axis, axis) < 1e-10)
    {
        return false; // 長さ 0(投影が捨てた線分)
    }
    if (gHair.thickWidth > 0.0 && s.width >= gHair.thickWidth)
    {
        return false; // 太い毛はハードウェア経路が描く
    }
    const float pad = s.width * 0.5 + 0.75;
    const float2 lo = min(s.p0, s.p1) - pad;
    const float2 hi = max(s.p0, s.p1) + pad;
    tileMin = max(int2(floor(lo / float(kHairTileSize))), int2(0, 0));
    tileMax = min(int2(floor(hi / float(kHairTileSize))), int2(gHair.tilesX, gHair.tilesY) - 1);
    return tileMin.x <= tileMax.x && tileMin.y <= tileMax.y;
}

// 線分がタイルに掛かるか(保守的: タイル中心から線分までの距離 ≤ タイルの半対角 + 幅の半分 + 画素の半対角)。
// 数える段と書く段で**同じ判定**を使う(数えた集合 = 書く集合)。
bool SegmentTouchesTile(HairScreenSegment s, int2 tile)
{
    const float2 center = (float2(tile) + 0.5) * float(kHairTileSize);
    const float2 ab = s.p1 - s.p0;
    if ((gHair.experimentFlags & kHairExperimentExactTile) != 0)
    {
        // 帯(線分を幅 + 画素の半対角ぶん広げた矩形)とタイルの矩形の分離軸判定(軸 4 本: x・y・線分の向き・法線)。
        const float halfTile = float(kHairTileSize) * 0.5;
        const float pad = s.width * 0.5 + 0.75;
        const float2 lo = min(s.p0, s.p1) - pad;
        const float2 hi = max(s.p0, s.p1) + pad;
        if (center.x + halfTile < lo.x || center.x - halfTile > hi.x || center.y + halfTile < lo.y || center.y - halfTile > hi.y)
        {
            return false;
        }
        const float invLength = rsqrt(max(dot(ab, ab), 1e-12));
        const float2 direction = ab * invLength;
        const float2 normal = float2(-direction.y, direction.x);
        const float2 relative = center - s.p0;
        // タイルの矩形を軸へ射影した半幅 = halfTile × (|axis.x| + |axis.y|)。
        const float tileAlong = halfTile * (abs(direction.x) + abs(direction.y));
        const float tileAcross = halfTile * (abs(normal.x) + abs(normal.y));
        const float along = dot(relative, direction);
        const float across = dot(relative, normal);
        const float segmentLength = dot(ab, ab) * invLength;
        return abs(across) <= tileAcross + pad && along >= -pad - tileAlong && along <= segmentLength + pad + tileAlong;
    }
    const float t = saturate(dot(center - s.p0, ab) / max(dot(ab, ab), 1e-12));
    const float reach = float(kHairTileSize) * 0.70710678 + s.width * 0.5 + 0.75;
    return length(center - (s.p0 + ab * t)) <= reach;
}

// 確定した段(割り当ての後だけ意味を持つ)。
uint TileLevel(uint tileIndex)
{
    RWByteAddressBuffer tileLevel = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileLevelUav;
    return tileLevel.Load(tileIndex * 4);
}

// ---- 1. クリア(1 スレッド = 1 タイル)----
[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairTileClear(uint3 id : SV_DispatchThreadID)
{
    RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gHair.statsUav;
    if (id.x == 0)
    {
        for (uint i = 0; i < kHairStatCount; ++i)
        {
            stats.Store(i * 4, 0u);
        }
    }
    if (id.x >= gHair.tilesX * gHair.tilesY)
    {
        return;
    }
    RWByteAddressBuffer histogram = (DescriptorHandle<RWByteAddressBuffer>)gHair.histogramUav;
    RWByteAddressBuffer tileCursor = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileCursorUav;
    for (uint c = 0; c < kHairLevelCount; ++c)
    {
        histogram.Store((id.x * kHairLevelCount + c) * 4, 0u);
    }
    tileCursor.Store(id.x * 4, 0u);
}

// ---- 2. タイルごとの度数表(1 スレッド = 1 線分)----
[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairTileCount(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHair.segmentCount)
    {
        return;
    }
    const HairScreenSegment s = LoadSegment(id.x);
    int2 tileMin, tileMax;
    if (!SegmentTileBounds(s, tileMin, tileMax))
    {
        return;
    }
    const uint levelClass = LevelClassOfSegment(s);
    RWByteAddressBuffer histogram = (DescriptorHandle<RWByteAddressBuffer>)gHair.histogramUav;
    for (int ty = tileMin.y; ty <= tileMax.y; ++ty)
    {
        for (int tx = tileMin.x; tx <= tileMax.x; ++tx)
        {
            if (SegmentTouchesTile(s, int2(tx, ty)))
            {
                histogram.InterlockedAdd(((uint(ty) * gHair.tilesX + uint(tx)) * kHairLevelCount + levelClass) * 4, 1u);
            }
        }
    }
}

// 段 L でのタイルの件数(階級 ≥ L の合計)。
void TileCountsAtLevels(uint tileIndex, out uint countAtLevel[kHairLevelCount])
{
    RWByteAddressBuffer histogram = (DescriptorHandle<RWByteAddressBuffer>)gHair.histogramUav;
    uint running = 0;
    for (int c = int(kHairLevelCount) - 1; c >= 0; --c)
    {
        running += histogram.Load((tileIndex * kHairLevelCount + uint(c)) * 4);
        countAtLevel[c] = running;
    }
}

// ---- 3. タイルの段(1 スレッド = 1 タイル)----
[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairBudgetTile(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHair.tilesX * gHair.tilesY)
    {
        return;
    }
    RWByteAddressBuffer tileLevel = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileLevelUav;
    RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gHair.statsUav;
    uint countAtLevel[kHairLevelCount];
    TileCountsAtLevels(id.x, countAtLevel);
    uint level = kHairLevelEmpty;
    for (uint l = 0; l < kHairLevelCount; ++l)
    {
        if (countAtLevel[l] <= gHair.maxTileEntries)
        {
            level = l;
            break;
        }
    }
    tileLevel.Store(id.x * 4, level);
    if (level == kHairLevelEmpty || countAtLevel[0] == 0)
    {
        return;
    }
    // 全体の上限のために、全タイル共通の下限を J にしたときの件数(= 段 max(level, J) の件数)を足す。
    for (uint j = 0; j < kHairLevelCount; ++j)
    {
        stats.InterlockedAdd((kHairStatLevelTotal + j) * 4, countAtLevel[max(level, j)]);
    }
}

// ---- 4. 全タイル共通の段の下限(1 スレッド)----
[numthreads(1, 1, 1)]
[shader("compute")]
void CsHairBudgetGlobal(uint3 id : SV_DispatchThreadID)
{
    RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gHair.statsUav;
    uint globalLevel = kHairLevelEmpty; // どの段でも収まらない = そのフレームは髪を描かない
    for (uint j = 0; j < kHairLevelCount; ++j)
    {
        if (stats.Load((kHairStatLevelTotal + j) * 4) <= gHair.maxEntries)
        {
            globalLevel = j;
            break;
        }
    }
    stats.Store(kHairStatGlobalLevel * 4, globalLevel);
}

// ---- 5. 段の確定と領域の割り当て(1 スレッド = 1 タイル)----
// 件数は度数表から正確に分かっている(段 ≥ 確定した段 の合計)ので、全タイルの合計は上限以下(段 4 が保証する)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairTileAllocate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHair.tilesX * gHair.tilesY)
    {
        return;
    }
    RWByteAddressBuffer tileLevel = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileLevelUav;
    RWByteAddressBuffer tileCount = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileCountUav;
    RWByteAddressBuffer tileOffset = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileOffsetUav;
    RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gHair.statsUav;
    uint countAtLevel[kHairLevelCount];
    TileCountsAtLevels(id.x, countAtLevel);
    uint level = tileLevel.Load(id.x * 4);
    const uint globalLevel = stats.Load(kHairStatGlobalLevel * 4);
    const bool hasHair = countAtLevel[0] > 0;
    if (level == kHairLevelEmpty || globalLevel == kHairLevelEmpty)
    {
        if (hasHair)
        {
            stats.InterlockedAdd(kHairStatEmptyTiles * 4, 1u);
        }
        level = kHairLevelEmpty;
    }
    else
    {
        level = max(level, globalLevel);
    }
    uint count = 0;
    uint offset = kHairNoOffset;
    if (level != kHairLevelEmpty)
    {
        count = countAtLevel[level];
        if (count > 0)
        {
            stats.InterlockedAdd(kHairStatEntryCursor * 4, count, offset);
            if (level > 0)
            {
                stats.InterlockedAdd(kHairStatReducedTiles * 4, 1u);
            }
        }
    }
    tileLevel.Store(id.x * 4, level);
    tileCount.Store(id.x * 4, count);
    tileOffset.Store(id.x * 4, offset);
}

// ---- 6. 線分番号を書く(1 スレッド = 1 線分。2 と同じ判定 + 確定した段)----
[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairTileWrite(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHair.segmentCount)
    {
        return;
    }
    const HairScreenSegment s = LoadSegment(id.x);
    int2 tileMin, tileMax;
    if (!SegmentTileBounds(s, tileMin, tileMax))
    {
        return;
    }
    const uint levelClass = LevelClassOfSegment(s);
    RWByteAddressBuffer tileOffset = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileOffsetUav;
    RWByteAddressBuffer tileCursor = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileCursorUav;
    RWByteAddressBuffer entries = (DescriptorHandle<RWByteAddressBuffer>)gHair.entriesUav;
    for (int ty = tileMin.y; ty <= tileMax.y; ++ty)
    {
        for (int tx = tileMin.x; tx <= tileMax.x; ++tx)
        {
            if (!SegmentTouchesTile(s, int2(tx, ty)))
            {
                continue;
            }
            const uint tileIndex = uint(ty) * gHair.tilesX + uint(tx);
            const uint level = TileLevel(tileIndex);
            const uint offset = tileOffset.Load(tileIndex * 4);
            if (level == kHairLevelEmpty || levelClass < level || offset == kHairNoOffset)
            {
                continue; // このタイルでは採用されない
            }
            uint rank;
            tileCursor.InterlockedAdd(tileIndex * 4, 1u, rank);
            entries.Store((offset + rank) * 4, id.x);
        }
    }
}

// ---- 被覆 ----
// 画素の正方形(1×1)を、線分の法線へ射影した輪郭は台形(面積 1)。その累積 F(x)(x = 法線方向の位置。画素中心が 0)。
// a = max(|n.x|, |n.y|)、b = min(…): 半幅 (a + b)/2、平らな部分の半幅 (a − b)/2、高さ 1/a。
float SquareProjectionCdf(float x, float a, float b)
{
    const float halfWidth = (a + b) * 0.5;
    const float flat = (a - b) * 0.5;
    const float height = 1.0 / a;
    if (x <= -halfWidth)
    {
        return 0.0;
    }
    if (x >= halfWidth)
    {
        return 1.0;
    }
    if (x < -flat)
    {
        const float u = x + halfWidth;
        return height * u * u / (2.0 * b); // b > 0(flat < halfWidth のときだけここへ来る)
    }
    if (x <= flat)
    {
        return height * b * 0.5 + height * (x + flat);
    }
    const float v = halfWidth - x;
    return 1.0 - height * v * v / (2.0 * b);
}

// 幅 w の帯と画素の正方形の重なり面積(d = 画素中心から中心線までの符号付き距離、n = 線分の単位法線)。
float StripCoverage(float d, float w, float2 n)
{
    const float a = max(abs(n.x), abs(n.y));
    const float b = min(abs(n.x), abs(n.y));
    return SquareProjectionCdf(d + w * 0.5, a, b) - SquareProjectionCdf(d - w * 0.5, a, b);
}

// 凸多角形を半平面 dot(n, x) ≤ d で切る(Sutherland–Hodgman の固定枠版)。
// 配列を動的な添字で詰め直すとスクラッチメモリに落ちて遅い(wave 全体が待つ)ので、辺ごとに 2 枠へ静的に書く:
//   内 → 内: (a, a)  /  内 → 外: (a, 出口)  /  外 → 内: (入口, 入口)  /  外 → 外: (入口, 入口)
// 使わない枠は辺上の点の複製で、出口 → 入口の辺に乗る = 面積(靴ひも公式)を変えない。頂点数は 2 倍になる(静的)。
void ClipFixed<let N : int>(float2 input[N], float2 n, float d, out float2 output[2 * N])
{
    float side[N];
    [unroll]
    for (int i = 0; i < N; ++i)
    {
        side[i] = dot(n, input[i]) - d;
    }
    // 入口(外 → 内)の交点。全部外の辺の枠に置く(無ければ最初の頂点 = 面積 0)。
    float2 entry = input[0];
    [unroll]
    for (int i = 0; i < N; ++i)
    {
        const int j = (i + 1) % N;
        if (side[i] > 0.0 && side[j] <= 0.0)
        {
            entry = lerp(input[i], input[j], side[i] / (side[i] - side[j]));
        }
    }
    [unroll]
    for (int i = 0; i < N; ++i)
    {
        const int j = (i + 1) % N;
        const bool insideA = side[i] <= 0.0;
        const bool insideB = side[j] <= 0.0;
        float2 crossing = entry;
        if (insideA != insideB)
        {
            crossing = lerp(input[i], input[j], side[i] / (side[i] - side[j]));
        }
        output[2 * i] = insideA ? input[i] : crossing;
        output[2 * i + 1] = insideA ? (insideB ? input[i] : crossing) : crossing;
    }
}

// 凸多角形と半平面 dot(n, x) ≤ d の共通部分の面積。多角形は作らず、靴ひも公式を「切った辺の寄与 + 出口 → 入口の辺」で直接足す。
float ClippedArea<let N : int>(float2 polygon[N], float2 n, float d)
{
    float side[N];
    [unroll]
    for (int i = 0; i < N; ++i)
    {
        side[i] = dot(n, polygon[i]) - d;
    }
    float twiceArea = 0.0;
    float2 exitPoint = polygon[0];
    float2 entryPoint = polygon[0];
    [unroll]
    for (int i = 0; i < N; ++i)
    {
        const int j = (i + 1) % N;
        const float2 a = polygon[i];
        const float2 b = polygon[j];
        const bool insideA = side[i] <= 0.0;
        const bool insideB = side[j] <= 0.0;
        if (insideA && insideB)
        {
            twiceArea += a.x * b.y - a.y * b.x;
        }
        else if (insideA != insideB)
        {
            const float2 crossing = lerp(a, b, side[i] / (side[i] - side[j]));
            if (insideA)
            {
                twiceArea += a.x * crossing.y - a.y * crossing.x;
                exitPoint = crossing;
            }
            else
            {
                twiceArea += crossing.x * b.y - crossing.y * b.x;
                entryPoint = crossing;
            }
        }
    }
    twiceArea += exitPoint.x * entryPoint.y - exitPoint.y * entryPoint.x; // 出口 → 入口(切り口の辺。交差が無ければ同じ点 = 0)
    return abs(twiceArea) * 0.5;
}

// ストランドの端に掛かる画素の被覆(厳密): 正方形を、帯の両側と端面(根: 軸方向 ≥ 0 / 先: 軸方向 ≤ 長さ)で切った多角形の面積。
// 座標は p0 を原点、画素の正方形の中心 = relative。端面で切った多角形(8 枠。両端なら 16 枠)を作り、
// 帯の面積は「法線方向 ≤ +幅/2 の面積 − ≤ −幅/2 の面積」で求める(多角形を作らない)。
float EndCapCoverage(float2 relative, float2 direction, float2 normal, float width, float segmentLength, bool clipRoot, bool clipTip)
{
    float2 square[4];
    square[0] = relative + float2(-0.5, -0.5);
    square[1] = relative + float2(0.5, -0.5);
    square[2] = relative + float2(0.5, 0.5);
    square[3] = relative + float2(-0.5, 0.5);
    float2 capped[8];
    if (clipRoot)
    {
        ClipFixed<4>(square, -direction, 0.0, capped);
    }
    else
    {
        ClipFixed<4>(square, direction, segmentLength, capped);
    }
    if (clipRoot && clipTip)
    {
        float2 both[16];
        ClipFixed<8>(capped, direction, segmentLength, both);
        return ClippedArea<16>(both, normal, width * 0.5) - ClippedArea<16>(both, normal, -width * 0.5);
    }
    return ClippedArea<8>(capped, normal, width * 0.5) - ClippedArea<8>(capped, normal, -width * 0.5);
}

// ---- 層の 64bit 表現 ----
// R11G11B10F(符号なし浮動小数点。指数 5bit・仮数 6 / 6 / 5bit)。
uint PackUnsignedFloat(float value, uint mantissaBits)
{
    // 半精度(符号なしの範囲)へ直してから仮数を切る: half = 指数 5bit + 仮数 10bit。
    const uint half = f32tof16(max(value, 0.0)) & 0x7FFFu;
    return half >> (10u - mantissaBits);
}
float UnpackUnsignedFloat(uint bits, uint mantissaBits)
{
    return f16tof32(bits << (10u - mantissaBits));
}
uint PackR11G11B10(float3 color)
{
    return PackUnsignedFloat(color.r, 6u) | (PackUnsignedFloat(color.g, 6u) << 11) | (PackUnsignedFloat(color.b, 5u) << 22);
}
float3 UnpackR11G11B10(uint bits)
{
    return float3(UnpackUnsignedFloat(bits & 0x7FFu, 6u), UnpackUnsignedFloat((bits >> 11) & 0x7FFu, 6u),
        UnpackUnsignedFloat((bits >> 22) & 0x3FFu, 5u));
}

// 深度の鍵(1..65535。手前ほど大きい。0 は「空」の印に使うので出さない)。視点距離の対数を 16bit に量子化する。
uint DepthKey(float z)
{
    const float f = saturate(log(max(z, 1e-6) / gHair.keyNear) * gHair.keyInvLogRange);
    return 65535u - uint(f * 65534.0 + 0.5);
}
float DepthFromKey(uint key)
{
    const float f = float(65535u - key) / 65534.0;
    return gHair.keyNear * exp(f / gHair.keyInvLogRange);
}

struct HairLayer
{
    uint key;            // 深度の鍵(最後の層だけ: 不透明度の和の半精度)
    float transmittance; // 1 − α
    float3 color;        // α 乗算済み
};

uint64_t PackLayer(HairLayer layer)
{
    const uint high = (layer.key << 16) | uint(saturate(layer.transmittance) * 65535.0 + 0.5);
    return (uint64_t(high) << 32) | uint64_t(PackR11G11B10(layer.color));
}
HairLayer UnpackLayer(uint64_t value)
{
    const uint high = uint(value >> 32);
    HairLayer layer;
    layer.key = high >> 16;
    layer.transmittance = float(high & 0xFFFFu) / 65535.0;
    layer.color = UnpackR11G11B10(uint(value & 0xFFFFFFFFull));
    return layer;
}

groupshared uint64_t gHairLayers[kHairTilePixels * kHairLayerCount];

// 断片を画素の層へ入れる。
void InsertFragment(uint pixelInTile, uint64_t fragment)
{
    const uint base = pixelInTile * kHairLayerCount;
    uint64_t carried = fragment;
    // 手前から kHairLayerCount − 1 個: 大きい方(手前)を残し、小さい方を次の層へ持っていく。
    for (uint layer = 0; layer + 1 < kHairLayerCount && carried != 0; ++layer)
    {
        uint64_t previous;
        InterlockedMax(gHairLayers[base + layer], carried, previous);
        carried = min(previous, carried);
    }
    if (carried == 0)
    {
        return;
    }
    // あふれた断片は最後の層へ混ぜる(和・積だけ = 順序に依らない)。最後の層は鍵の代わりに不透明度の和(半精度)を持つ。
    const HairLayer incoming = UnpackLayer(carried);
    const float incomingAlpha = 1.0 - incoming.transmittance;
    uint64_t expected = gHairLayers[base + kHairLayerCount - 1];
    for (uint attempt = 0; attempt < 256; ++attempt)
    {
        HairLayer result;
        float alphaSum = incomingAlpha;
        result.transmittance = incoming.transmittance;
        result.color = incoming.color;
        if (expected != 0)
        {
            const HairLayer existing = UnpackLayer(expected);
            alphaSum += f16tof32(existing.key);
            result.transmittance *= existing.transmittance;
            result.color += existing.color;
        }
        // 不透明度の和は 0 にしない(値全体が 0 = 「空」の印になる)。
        result.key = max(f32tof16(alphaSum) & 0xFFFFu, 1u);
        const uint64_t merged = PackLayer(result);
        uint64_t original;
        InterlockedCompareExchange(gHairLayers[base + kHairLayerCount - 1], expected, merged, original);
        if (original == expected)
        {
            return;
        }
        expected = original;
    }
}

// ---- 線分 1 本の下ごしらえと、画素 1 つの被覆(64bit / 32bit の経路で共通)----
struct HairSegmentSetup
{
    HairScreenSegment s;
    float2 axis;
    float2 direction;
    float2 normal;
    float invLength;
    float segmentLength;
    float squareHalfAlongAxis; // 画素の正方形を軸方向へ射影した半幅(端面に掛かるかの判定)
    float2 nextStart;          // 次の線分(折れ曲がりの外側の扇形の判定。同じストランドの線分は番号が連続)
    float2 nextAxis;
    bool isRoot;
    bool isTip;
    bool hasJoint;
};

HairSegmentSetup SetupSegment(uint segmentIndex)
{
    HairSegmentSetup g;
    g.s = LoadSegment(segmentIndex);
    g.axis = g.s.p1 - g.s.p0;
    const float lengthSq = dot(g.axis, g.axis);
    g.invLength = rsqrt(lengthSq);
    g.segmentLength = lengthSq * g.invLength;
    g.direction = g.axis * g.invLength;
    g.normal = float2(-g.direction.y, g.direction.x);
    g.squareHalfAlongAxis = (abs(g.direction.x) + abs(g.direction.y)) * 0.5;
    const bool noEndCaps = (gHair.experimentFlags & kHairExperimentNoEndCaps) != 0;
    g.isRoot = !noEndCaps && (g.s.packed & kHairSegmentRoot) != 0;
    g.isTip = !noEndCaps && (g.s.packed & kHairSegmentTip) != 0;
    // 折れ曲がりの外側の扇形はこの線分(根側)が受け持つ。次の線分の向きが要る。
    g.nextStart = g.s.p1;
    g.nextAxis = g.axis;
    if (!g.isTip && !noEndCaps)
    {
        const HairScreenSegment next = LoadSegment(segmentIndex + 1);
        g.nextStart = next.p0;
        g.nextAxis = next.p1 - next.p0;
    }
    g.hasJoint = false;
    if (!g.isTip && !noEndCaps && (gHair.experimentFlags & kHairExperimentNoJoints) == 0 && dot(g.nextAxis, g.nextAxis) > 1e-10)
    {
        // 扇形の面積 ≈ 幅² × 曲がり角 / 2(角は sin で代用 = 小さい角では同じ)。
        const float2 nextDirection = g.nextAxis * rsqrt(dot(g.nextAxis, g.nextAxis));
        const float bend = abs(g.direction.x * nextDirection.y - g.direction.y * nextDirection.x);
        g.hasJoint = g.s.width * g.s.width * bend * 0.5 > kHairJointMinArea;
    }
    return g;
}

// 点ごとの色(根側・先側)。色バッファが無ければ白。
void LoadSegmentColors(HairSegmentSetup g, out float3 color0, out float3 color1)
{
    color0 = float3(1.0, 1.0, 1.0);
    color1 = float3(1.0, 1.0, 1.0);
    if (gHair.colorsSrv != kInvalidResourceIndex)
    {
        ByteAddressBuffer colors = (DescriptorHandle<ByteAddressBuffer>)gHair.colorsSrv;
        const uint pointIndex = g.s.packed & kHairSegmentPointMask;
        color0 = colors.Load<float3>(pointIndex * kHairColorStride);
        color1 = colors.Load<float3>((pointIndex + 1) * kHairColorStride);
    }
}

// 画素 1 つの被覆(0 = 掛からない)。t = 軸方向の位置(0..1 に切る前)。keepInverse = 間引いたタイルの 1 / g。
float FragmentCoverage(HairSegmentSetup g, int2 pixel, float keepInverse, out float t)
{
    const float2 center = float2(pixel) + 0.5;
    const float2 relative = center - g.s.p0;
    const float along = dot(relative, g.direction); // 軸方向の位置(画素)
    t = along * g.invLength;
    float coverage = 0.0;
    if ((gHair.experimentFlags & kHairExperimentWuLine) != 0)
    {
        // 計測用の近似: 中心線からの距離 1 画素で 0 になる線形の重み × 幅(1 歩 2 画素)。帯の式の代わり。
        if (t >= 0.0 && t < 1.0)
        {
            coverage = saturate(1.0 - abs(dot(relative, g.normal))) * g.s.width;
        }
        return min(coverage * keepInverse, 1.0);
    }
    const bool nearRoot = g.isRoot && abs(along) < g.squareHalfAlongAxis;
    const bool nearTip = g.isTip && abs(along - g.segmentLength) < g.squareHalfAlongAxis;
    if (nearRoot || nearTip)
    {
        // ストランドの端に掛かる画素: 厳密な重なり面積。
        coverage = EndCapCoverage(relative, g.direction, g.normal, g.s.width, g.segmentLength, nearRoot, nearTip);
    }
    else if (t >= 0.0 && t < 1.0)
    {
        coverage = StripCoverage(dot(relative, g.normal), g.s.width, g.normal);
    }
    else if (t >= 1.0 && g.hasJoint)
    {
        // 折れ曲がりの外側: 次の線分でも範囲外(t < 0)の画素だけ。継ぎ目の頂点までの距離で求める(丸い継ぎ手)。
        const float tNext = dot(center - g.nextStart, g.nextAxis);
        if (tNext < 0.0)
        {
            const float2 fromJoint = center - g.s.p1;
            const float jointDistance = length(fromJoint);
            coverage = StripCoverage(jointDistance, g.s.width, fromJoint / max(jointDistance, 1e-6));
        }
    }
    return min(coverage * keepInverse, 1.0);
}

// 断片の入れ先(層の持ち方)。64bit のアトミックが使える機種と使えない機種で実装を分ける(コンパイル時に特殊化される)。
interface IHairFragmentSink
{
    // pixelInTile = タイル内の画素の番号、entry = タイルの線分一覧の中の順位、color = α 乗算済み。
    void Insert(uint pixelInTile, int2 pixel, uint entry, float z, float coverage, float3 color);
};

// 線分 1 本の走査の段取り: 長い方の軸(major)に沿って 1 画素ずつ進み、各位置で短い方の軸(minor)の帯に掛かる画素だけを見る(タイルの中だけ)。
struct HairScanSetup
{
    HairSegmentSetup g;
    float3 color0;
    float3 color1;
    bool xMajor;
    float majorStart;
    float minorStart;
    float slope;      // |slope| ≤ 1
    float reach;      // minor の走査の半幅(major 1 歩あたり)
    int majorFirst;   // タイル内の major の範囲
    int majorLast;
    int minorLo;
    int minorHi;
};

HairScanSetup SetupScan(uint segmentIndex, int2 tileOrigin, int2 tileLast)
{
    HairScanSetup sc;
    sc.g = SetupSegment(segmentIndex);
    LoadSegmentColors(sc.g, sc.color0, sc.color1);
    const HairSegmentSetup g = sc.g;
    sc.xMajor = abs(g.axis.x) >= abs(g.axis.y);
    sc.majorStart = sc.xMajor ? g.s.p0.x : g.s.p0.y;
    const float majorEnd = sc.xMajor ? g.s.p1.x : g.s.p1.y;
    sc.minorStart = sc.xMajor ? g.s.p0.y : g.s.p0.x;
    sc.slope = sc.xMajor ? g.axis.y / g.axis.x : g.axis.x / g.axis.y;
    const float majorCos = max(abs(sc.xMajor ? g.direction.x : g.direction.y), 0.70710678);
    // 被覆が 0 でない画素中心は、中心線から「幅/2 + 画素の正方形を法線へ射影した半幅 (|n.x| + |n.y|)/2」の内側だけ
    // (StripCoverage の支持幅。軸に平行な線で 0.5、45° で 0.707)。minor の走査はそれを major 1 歩あたりに直した幅。
    const float support = g.s.width * 0.5 + (abs(g.normal.x) + abs(g.normal.y)) * 0.5;
    sc.reach = support / majorCos;
    // 端面・継ぎ目の外側の画素(中心の t が範囲外)は、端点から support(継ぎ目の扇形も同じ半径)の内側だけ。
    float majorPad = (g.isRoot || g.isTip || g.hasJoint) ? support : 0.0;
    if ((gHair.experimentFlags & kHairExperimentTightReach) != 0)
    {
        // 計測用: 帯の幅 + 画素の半幅だけ(斜めの画素の角と、端・継ぎ目の外側は落ちる)。
        sc.reach = (g.s.width * 0.5 + 0.5) / majorCos;
        majorPad = 0.0;
    }
    if ((gHair.experimentFlags & kHairExperimentWuLine) != 0)
    {
        sc.reach = 1.0;
        majorPad = 0.5;
    }
    sc.majorFirst = max(int(floor(min(sc.majorStart, majorEnd) - majorPad)), sc.xMajor ? tileOrigin.x : tileOrigin.y);
    sc.majorLast = min(int(floor(max(sc.majorStart, majorEnd) + majorPad)), sc.xMajor ? tileLast.x : tileLast.y);
    sc.minorLo = sc.xMajor ? tileOrigin.y : tileOrigin.x;
    sc.minorHi = sc.xMajor ? tileLast.y : tileLast.x;
    return sc;
}

// タイル内の major の歩数(走査の仕事量。スレッドへの割り当ての単位)。
uint ScanSteps(HairScanSetup sc)
{
    return uint(max(sc.majorLast - sc.majorFirst + 1, 0));
}

// 歩数の上界を線分 1 本の読み込みだけで出す(次の線分・色は読まない)。端の広げ幅は常に付ける(継ぎ目の有無を見ない)ので
// 本当の歩数以上になる。割り当てはこの上界で行い、処理は本当の範囲で打ち切る(余った歩は何もしない)。
uint ScanStepsUpperBound(uint segmentIndex, int2 tileOrigin, int2 tileLast)
{
    const HairScreenSegment s = LoadSegment(segmentIndex);
    const float2 axis = s.p1 - s.p0;
    if (dot(axis, axis) < 1e-10)
    {
        return 0u;
    }
    const bool xMajor = abs(axis.x) >= abs(axis.y);
    const float2 direction = axis * rsqrt(dot(axis, axis));
    const float support = s.width * 0.5 + (abs(direction.y) + abs(direction.x)) * 0.5; // 法線の成分の和 = 向きの成分の和
    float majorPad = support;
    if ((gHair.experimentFlags & kHairExperimentTightReach) != 0)
    {
        majorPad = 0.0;
    }
    if ((gHair.experimentFlags & kHairExperimentWuLine) != 0)
    {
        majorPad = 0.5;
    }
    const float majorStart = xMajor ? s.p0.x : s.p0.y;
    const float majorEnd = xMajor ? s.p1.x : s.p1.y;
    const int majorFirst = max(int(floor(min(majorStart, majorEnd) - majorPad)), xMajor ? tileOrigin.x : tileOrigin.y);
    const int majorLast = min(int(floor(max(majorStart, majorEnd) + majorPad)), xMajor ? tileLast.x : tileLast.y);
    return uint(max(majorLast - majorFirst + 1, 0));
}

// major 1 歩: minor の帯に掛かる画素の断片を sink へ入れる。
void RasterizeStep<TSink : IHairFragmentSink, let kEarlyOut : bool>(TSink sink, HairScanSetup sc, int major, uint rank,
    int2 tileOrigin, float keepInverse, bool useSorted, bool depthTest)
{
    const float minorCenter = sc.minorStart + (float(major) + 0.5 - sc.majorStart) * sc.slope;
    const int minorFirst = max(int(floor(minorCenter - sc.reach)), sc.minorLo);
    const int minorLast = min(int(floor(minorCenter + sc.reach)), sc.minorHi);
    for (int minor = minorFirst; minor <= minorLast; ++minor)
    {
        const int2 pixel = sc.xMajor ? int2(major, minor) : int2(minor, major);
        const int2 local = pixel - tileOrigin;
        const uint pixelInTile = uint(local.y) * kHairTileSize + uint(local.x);
        if (kEarlyOut && useSorted && asfloat(gHairCommittedTransmittance[pixelInTile]) < gHair.transmittanceCutoff)
        {
            continue; // この画素は前の周回までの断片で不透明(奥行き順に書いているので、この断片はその奥)
        }
        float t;
        const float coverage = FragmentCoverage(sc.g, pixel, keepInverse, t);
        if (coverage <= 0.0)
        {
            continue;
        }
        const float tClamped = saturate(t);
        const float z = lerp(sc.g.s.z0, sc.g.s.z1, tClamped);
        if (depthTest)
        {
            // 不透明より奥の断片は捨てる(画素単位)。
            Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gHair.depthSrv;
            const float depth = depthTex.Load(int3(pixel, 0));
            if (depth > 0.0 && z > gHair.depthLinearizeMul / (gHair.depthLinearizeAdd - depth))
            {
                continue;
            }
        }
        if (kEarlyOut)
        {
            MultiplyPixelTransmittance(pixelInTile, 1.0 - coverage);
        }
        sink.Insert(pixelInTile, pixel, rank, z, coverage, lerp(sc.color0, sc.color1, tClamped) * coverage);
    }
}

// 周回(256 本)の中の仕事の均し: 線分ごとの歩数の前置和を取り、歩数の総和を 256 スレッドへ均等に割る
// (スレッドは線分の途中から引き継ぐ = wave が一番長い線分を待たない)。
// 前置和は**スレッド番号(SV_GroupIndex)の順**で取る。wave の命令(WavePrefixSum / WaveActiveSum)は使わない: wave の中の lane の並びと
// 「wave = スレッド番号の連続した塊」は実装依存で、それを前提にした前置和では断片が抜ける機種があった
// (RTX 3070 / ドライバ 32.0.16.1088 で、1 画素に 21 本重ねたうち 10 本が抜けた。どちらの前提が崩れていたかは未確認)。
// 取り方は 2 段: 16 スレッドずつの塊の和(塊の先頭のスレッドが書く)と、塊の中の自分より前の和(各スレッドが読む。最大 15 語)。
// 共有メモリは最小に(層の 16KB に足すと占有率が落ちる): 歩数 / 前置和が 1 スレッド 1 語、塊の和が 16 語。1 周回の歩数の和 < 65536。
static const uint kHairScanBlock = 16;
static const uint kHairScanBlockCount = kHairTilePixels / kHairScanBlock;
groupshared uint gHairStepScan[kHairTilePixels];           // 同期 1 の後: 自分の線分の歩数 → 同期 3 の後: 包含前置和(スレッド番号の順)
groupshared uint gHairBlockTotals[kHairScanBlockCount];    // 塊ごとの歩数の和(下位 16bit)と最大(上位 16bit)

uint StepScan(uint i)
{
    return gHairStepScan[i];
}

uint LoadRoundEntry(uint entryOffset, uint rank, bool useSorted)
{
    RWByteAddressBuffer entries = (DescriptorHandle<RWByteAddressBuffer>)gHair.entriesUav;
    RWByteAddressBuffer sorted = (DescriptorHandle<RWByteAddressBuffer>)gHair.sortedEntriesUav;
    return useSorted ? sorted.Load((entryOffset + rank) * 4) : entries.Load((entryOffset + rank) * 4);
}

// 1 周回 = タイルの線分 round × 256 … +255(並べ替えがあればその順位)。覆う画素の断片を sink へ入れる。呼ぶ前後に同期が要る。
void WriteTileFragments<TSink : IHairFragmentSink, let kEarlyOut : bool>(TSink sink, uint groupIndex, uint count, uint entryOffset,
    int2 tileOrigin, int2 tileLast, float keepInverse, bool useSorted, uint round)
{
    const bool depthTest = gHair.depthSrv != kInvalidResourceIndex;
    const uint base = round * kHairTilePixels;
    const uint n = min(count - base, kHairTilePixels);

    // 1) 自分の線分の歩数を共有メモリへ置く(自分の語だけに書く)。
    uint steps = 0;
    if (groupIndex < n)
    {
        steps = ScanStepsUpperBound(LoadRoundEntry(entryOffset, base + groupIndex, useSorted), tileOrigin, tileLast);
    }
    gHairStepScan[groupIndex] = steps;
    GroupMemoryBarrierWithGroupSync();

    // 2) 塊の和と最大(塊の先頭のスレッド)、塊の中の自分より前の和(各スレッド)。読むのは同期 1 で確定した歩数だけ。
    const uint block = groupIndex / kHairScanBlock;
    const uint blockFirst = block * kHairScanBlock;
    uint beforeInBlock = 0;
    for (uint i = blockFirst; i < groupIndex; ++i)
    {
        beforeInBlock += gHairStepScan[i];
    }
    if (groupIndex == blockFirst)
    {
        uint blockTotal = 0;
        uint blockMax = 0;
        for (uint i = 0; i < kHairScanBlock; ++i)
        {
            const uint value = gHairStepScan[blockFirst + i];
            blockTotal += value;
            blockMax = max(blockMax, value);
        }
        gHairBlockTotals[block] = (blockTotal & 0xFFFFu) | (blockMax << 16);
    }
    GroupMemoryBarrierWithGroupSync();
    uint blockBase = 0;
    uint total = 0;
    uint maxSteps = 0;
    for (uint b = 0; b < kHairScanBlockCount; ++b)
    {
        const uint t = gHairBlockTotals[b] & 0xFFFFu;
        blockBase += b < block ? t : 0u;
        total += t;
        maxSteps = max(maxSteps, gHairBlockTotals[b] >> 16);
    }
    // 歩数のばらつきが小さい周回(最大 × 256 ≤ 1.5 × 総和)は均さない: 1 スレッド 1 線分(段取りを 2 回しない・二分探索しない)。
    // ばらつきは全スレッドで同じ値から決まる(分岐は一様)。
    if (maxSteps * kHairTilePixels <= total + total / 2)
    {
        if (groupIndex < n)
        {
            const HairScanSetup sc = SetupScan(LoadRoundEntry(entryOffset, base + groupIndex, useSorted), tileOrigin, tileLast);
            for (int major = sc.majorFirst; major <= sc.majorLast; ++major)
            {
                RasterizeStep<TSink, kEarlyOut>(sink, sc, major, base + groupIndex, tileOrigin, keepInverse, useSorted, depthTest);
            }
        }
        return;
    }
    // 自分の語を「歩数」から「包含前置和」へ書き換える(歩数を読む処理は同期 2 までに全スレッドが終えている)。
    gHairStepScan[groupIndex] = blockBase + beforeInBlock + steps;
    GroupMemoryBarrierWithGroupSync();

    // 3) 自分の受け持ち = 歩数 [lo, hi)。包含前置和 > lo となる最初の線分を二分探索して、順に引き継ぐ。
    const uint lo = (total * groupIndex) / kHairTilePixels;
    const uint hi = (total * (groupIndex + 1)) / kHairTilePixels;
    if (lo >= hi)
    {
        return;
    }
    uint first = 0;
    {
        uint l = 0;
        uint r = n;
        while (l < r)
        {
            const uint m = (l + r) / 2;
            if (StepScan(m) > lo)
            {
                r = m;
            }
            else
            {
                l = m + 1;
            }
        }
        first = l;
    }
    for (uint i = first; i < n; ++i)
    {
        const uint inclusive = StepScan(i);
        const uint exclusive = i == 0 ? 0u : StepScan(i - 1);
        if (exclusive >= hi)
        {
            break;
        }
        if (inclusive == exclusive)
        {
            continue; // 歩数 0
        }
        const HairScanSetup sc = SetupScan(LoadRoundEntry(entryOffset, base + i, useSorted), tileOrigin, tileLast);
        const uint from = max(lo, exclusive) - exclusive;
        // 上界で割り当てたので、本当の歩数(majorFirst は上界と同じ始点)で打ち切る。
        const uint to = min(min(hi, inclusive) - exclusive, ScanSteps(sc));
        for (uint k = from; k < to; ++k)
        {
            RasterizeStep<TSink, kEarlyOut>(sink, sc, sc.majorFirst + int(k), base + i, tileOrigin, keepInverse, useSorted, depthTest);
        }
    }
}

// 合成の途中経過(手前から層を重ねていく)。
struct HairResolve
{
    float3 color;
    float transmittance;
    float hairDepth;    // 累積被覆がしきい値を超えた層の視点距離(0 = 超えない)
    uint lastSortedKey; // あふれた断片の層(鍵を持たない)がしきい値を超えたときに使う、直前の層の鍵

    [mutating] void Add(float3 layerColor, float layerTransmittance, uint depthKey)
    {
        if (depthKey != 0)
        {
            lastSortedKey = depthKey;
        }
        color += layerColor * transmittance;
        transmittance *= layerTransmittance;
        if (hairDepth == 0.0 && 1.0 - transmittance > gHair.depthCoverage && lastSortedKey != 0)
        {
            hairDepth = DepthFromKey(lastSortedKey);
        }
    }
};

HairResolve MakeHairResolve()
{
    HairResolve r;
    r.color = float3(0.0, 0.0, 0.0);
    r.transmittance = 1.0;
    r.hairDepth = 0.0;
    r.lastSortedKey = 0;
    return r;
}

void StoreResolve(uint2 outputPixel, HairResolve r)
{
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)gHair.outputUav;
    output[outputPixel] = float4(r.color, r.transmittance);
    if (gHair.depthOutputUav != kInvalidResourceIndex)
    {
        RWTexture2D<float> depthOutput = (DescriptorHandle<RWTexture2D<float>>)gHair.depthOutputUav;
        depthOutput[outputPixel] = r.hairDepth;
    }
}

// タイルの件数・先頭・間引きの倍率。
void LoadTile(uint tileIndex, out uint count, out uint entryOffset, out float keepInverse)
{
    RWByteAddressBuffer tileCount = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileCountUav;
    RWByteAddressBuffer tileOffset = (DescriptorHandle<RWByteAddressBuffer>)gHair.tileOffsetUav;
    entryOffset = tileOffset.Load(tileIndex * 4);
    count = entryOffset == kHairNoOffset ? 0u : tileCount.Load(tileIndex * 4);
    // 間引いたタイルでは、残した毛の被覆を 1 / g 倍する(上限 1)。本数 LOD の間引き(乱数 < lodKeep)も同じ乱数なので、
    // 残っている割合 = min(lodKeep, 2^-段)。
    const float budgetKeep = count == 0u ? 1.0 : 1.0 / float(1u << min(TileLevel(tileIndex), kHairLevelCount - 1u));
    keepInverse = 1.0 / max(min(budgetKeep, saturate(gHair.lodKeep)), 1.0 / 256.0);
}

// ---- 手前からの打ち切り(奥行き順の周回)----
// タイルの線分番号をグループ共有メモリで「近い方の端の視点距離」の升(8 枚)ごとに並べ替え(計数ソート)、256 本ずつの周回で書く。
// 周回ごとに、タイルの全画素の透過率がしきい値を下回っていれば残りの周回を飛ばす。全レーンが毎周回 1 本ずつ持つ(均衡)。
// 升の中の並びは順不同なので、打ち切りの誤差は 1 升の幅 + 線分の奥行き差(境界をまたぐ線分)。件数が表に入らないタイルは並べ替えない。
static const uint kHairSlabCount = 8;
groupshared uint gHairSlabRange[2];                        // 近い方の端の視点距離の min / max(float のビット。正なので整数順)
groupshared uint gHairSlabCursor[kHairSlabCount];          // 升ごとの件数 → 先頭(前置和)→ 書き込みのカーソル
groupshared uint gHairOpaquePixels;                        // 透過率がしきい値を下回った画素の数(累積)
groupshared uint gHairPixelTransmittance[kHairTilePixels]; // 画素ごとの全断片の透過率の積(float のビット。打ち切りの判定)
groupshared uint gHairCommittedTransmittance[kHairTilePixels]; // 前の周回までの積(画素単位の棄却はこれで判定する。同じ周回の断片は順不同なので見ない)
// 並べ替えた線分番号はグループ共有メモリではなくグローバルのバッファ(sortedEntriesUav。タイルの領域は自分のグループ専用)へ書く:
// 共有メモリを増やすと占有率が落ちて 64bit のアトミックの待ちが隠せなくなる(表 8KB で 2 倍遅くなった)。

bool UseSortedRounds(uint count)
{
    return gHair.transmittanceCutoff > 0.0 && count > kHairTilePixels;
}

// 0: 表と範囲を空にする(同期の前)。
void ResetSort(uint groupIndex)
{
    if (groupIndex == 0)
    {
        gHairSlabRange[0] = 0xFFFFFFFFu;
        gHairSlabRange[1] = 0u;
        gHairOpaquePixels = 0u;
    }
    if (groupIndex < kHairSlabCount)
    {
        gHairSlabCursor[groupIndex] = 0u;
    }
}

float EntryNearDistance(uint entryOffset, uint e)
{
    RWByteAddressBuffer entries = (DescriptorHandle<RWByteAddressBuffer>)gHair.entriesUav;
    const HairScreenSegment s = LoadSegment(entries.Load((entryOffset + e) * 4));
    return max(min(s.z0, s.z1), 0.0);
}

// 1: 範囲を集める(同期 → 2)。
void CollectSlabRange(uint groupIndex, uint count, uint entryOffset)
{
    for (uint e = groupIndex; e < count; e += kHairTilePixels)
    {
        const uint z = asuint(EntryNearDistance(entryOffset, e));
        InterlockedMin(gHairSlabRange[0], z);
        InterlockedMax(gHairSlabRange[1], z);
    }
}

uint SlabOfDistance(float z)
{
    const float zMin = asfloat(gHairSlabRange[0]);
    const float zMax = asfloat(gHairSlabRange[1]);
    return min(uint(max(z - zMin, 0.0) * (float(kHairSlabCount) / max(zMax - zMin, 1e-6))), kHairSlabCount - 1u);
}

// 2: 升ごとの件数(同期 → 3)。
void CountSlabs(uint groupIndex, uint count, uint entryOffset)
{
    for (uint e = groupIndex; e < count; e += kHairTilePixels)
    {
        InterlockedAdd(gHairSlabCursor[SlabOfDistance(EntryNearDistance(entryOffset, e))], 1u);
    }
}

// 3: 前置和(1 スレッド。同期 → 4)。
void PrefixSlabs(uint groupIndex)
{
    if (groupIndex == 0)
    {
        uint running = 0;
        for (uint slab = 0; slab < kHairSlabCount; ++slab)
        {
            const uint n = gHairSlabCursor[slab];
            gHairSlabCursor[slab] = running;
            running += n;
        }
    }
}

// 4: 並べ替えた番号を書く(同期 → 周回)。
void ScatterSorted(uint groupIndex, uint count, uint entryOffset)
{
    RWByteAddressBuffer entries = (DescriptorHandle<RWByteAddressBuffer>)gHair.entriesUav;
    RWByteAddressBuffer sorted = (DescriptorHandle<RWByteAddressBuffer>)gHair.sortedEntriesUav;
    for (uint e = groupIndex; e < count; e += kHairTilePixels)
    {
        uint rank;
        InterlockedAdd(gHairSlabCursor[SlabOfDistance(EntryNearDistance(entryOffset, e))], 1u, rank);
        sorted.Store((entryOffset + rank) * 4, entries.Load((entryOffset + e) * 4));
    }
}

// 画素の透過率に断片の (1 − 被覆) を掛ける(打ち切りの判定用。語ごとの比較交換)。
void MultiplyPixelTransmittance(uint pixelInTile, float transmittance)
{
    uint expected = gHairPixelTransmittance[pixelInTile];
    for (uint attempt = 0; attempt < 256; ++attempt)
    {
        uint original;
        InterlockedCompareExchange(gHairPixelTransmittance[pixelInTile], expected, asuint(asfloat(expected) * transmittance), original);
        if (original == expected)
        {
            return;
        }
        expected = original;
    }
}

// 周回を書き終えた後: 自分の画素が不透明になっていれば数える(1 画素 1 回)。全画素が不透明なら true(全スレッドで同じ値)。
bool NoteOpaqueAndCheckTile(uint groupIndex, inout bool countedOpaque, bool pixelOpaque)
{
    gHairCommittedTransmittance[groupIndex] = gHairPixelTransmittance[groupIndex]; // この周回までを確定(次の周回の棄却に使う)
    if (!countedOpaque && pixelOpaque)
    {
        countedOpaque = true;
        InterlockedAdd(gHairOpaquePixels, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    return gHairOpaquePixels >= kHairTilePixels;
}

void NoteEarlyOut(uint groupIndex)
{
    if (groupIndex == 0)
    {
        RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gHair.statsUav;
        stats.InterlockedAdd(kHairStatEarlyOutTiles * 4, 1u);
    }
}

// 並べ替えの段取り(同期を含む。useSorted はグループ内で一様)。
void PrepareSortedRounds(uint groupIndex, uint count, uint entryOffset, bool useSorted)
{
    gHairPixelTransmittance[groupIndex] = asuint(1.0);
    gHairCommittedTransmittance[groupIndex] = asuint(1.0);
    if (useSorted)
    {
        ResetSort(groupIndex);
    }
    GroupMemoryBarrierWithGroupSync();
    if (useSorted)
    {
        CollectSlabRange(groupIndex, count, entryOffset);
    }
    GroupMemoryBarrierWithGroupSync();
    if (useSorted)
    {
        CountSlabs(groupIndex, count, entryOffset);
    }
    GroupMemoryBarrierWithGroupSync();
    if (useSorted)
    {
        PrefixSlabs(groupIndex);
    }
    GroupMemoryBarrierWithGroupSync();
    if (useSorted)
    {
        ScatterSorted(groupIndex, count, entryOffset);
    }
    AllMemoryBarrierWithGroupSync(); // 並べ替えた番号はグローバルのバッファ(UAV)に書いた = 共有メモリだけの同期では見えない
}

// ---- 7. 書き込みと合成(タイル 1 つ = スレッドグループ 1 つ。64bit のアトミック)----
struct HairLayerSink64 : IHairFragmentSink
{
    void Insert(uint pixelInTile, int2 pixel, uint entry, float z, float coverage, float3 color)
    {
        HairLayer fragment;
        fragment.key = DepthKey(z);
        fragment.transmittance = 1.0 - coverage;
        fragment.color = color;
        InsertFragment(pixelInTile, PackLayer(fragment));
    }
};

void RasterTile64<let kEarlyOut : bool>(uint3 groupId, uint3 groupThreadId, uint groupIndex)
{
    uint count, entryOffset;
    float keepInverse;
    LoadTile(groupId.y * gHair.tilesX + groupId.x, count, entryOffset, keepInverse);
    // 髪の掛からないタイル(画面の大半)は層に触らない: 空にもせず、合成もせず、透過率 1 を書くだけ。
    // (グループ内の同期はスレッドごとに分岐できないので、同期の呼び出し自体は残す。)
    const bool tileEmpty = count == 0u;

    // 層を空にする(自分の画素のぶん)。
    if (!tileEmpty)
    {
        for (uint l = 0; l < kHairLayerCount; ++l)
        {
            gHairLayers[groupIndex * kHairLayerCount + l] = 0;
        }
    }
    // 奥行き順の周回(手前からの打ち切り)。useSorted はグループ内で一様(件数と定数だけで決まる)。
    // 打ち切りの無いエントリは共有メモリを参照しない(共有メモリが増えると占有率が落ちる)。
    const bool useSorted = kEarlyOut && UseSortedRounds(count);
    if (kEarlyOut)
    {
        PrepareSortedRounds(groupIndex, count, entryOffset, useSorted);
    }
    else
    {
        GroupMemoryBarrierWithGroupSync();
    }

    const int2 tileOrigin = int2(groupId.xy * kHairTileSize);
    const int2 tileLast = min(tileOrigin + int(kHairTileSize) - 1, int2(gHair.width, gHair.height) - 1);
    const uint2 outputPixel = groupId.xy * kHairTileSize + groupThreadId.xy;
    const bool pixelOutside = outputPixel.x >= gHair.width || outputPixel.y >= gHair.height;
    HairLayerSink64 sink;
    const uint rounds = (count + kHairTilePixels - 1) / kHairTilePixels;
    bool countedOpaque = false;
    for (uint round = 0; round < rounds; ++round)
    {
        WriteTileFragments<HairLayerSink64, kEarlyOut>(sink, groupIndex, count, entryOffset, tileOrigin, tileLast, keepInverse, useSorted, round);
        GroupMemoryBarrierWithGroupSync();
        if (kEarlyOut && useSorted && round + 1 < rounds)
        {
            // 自分の画素の透過率(全断片の積)。画面外の画素は不透明扱い。
            const float transmittance = asfloat(gHairPixelTransmittance[groupIndex]);
            if (NoteOpaqueAndCheckTile(groupIndex, countedOpaque, pixelOutside || transmittance < gHair.transmittanceCutoff))
            {
                NoteEarlyOut(groupIndex);
                break;
            }
        }
    }

    // ---- 合成: 自分の画素の層を手前から。----
    if (pixelOutside)
    {
        return;
    }
    HairResolve resolve = MakeHairResolve();
    for (uint k = 0; k < kHairLayerCount && !tileEmpty; ++k)
    {
        const uint64_t value = gHairLayers[groupIndex * kHairLayerCount + k];
        if (value == 0)
        {
            continue;
        }
        const HairLayer layer = UnpackLayer(value);
        if (k + 1 == kHairLayerCount)
        {
            // 最後の層は「あふれた断片の和」。互いの遮りぶんを (1 − 透過率)/ 不透明度の和 で正す(断片が 1 つなら 1)。
            resolve.Add(layer.color * ((1.0 - layer.transmittance) / max(f16tof32(layer.key), 1e-6)), layer.transmittance, 0u);
        }
        else
        {
            resolve.Add(layer.color, layer.transmittance, layer.key);
        }
    }
    StoreResolve(outputPixel, resolve);
}

[numthreads(kHairTileSize, kHairTileSize, 1)]
[shader("compute")]
void CsHairRaster(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    RasterTile64<false>(groupId, groupThreadId, groupIndex);
}

[numthreads(kHairTileSize, kHairTileSize, 1)]
[shader("compute")]
void CsHairRasterEarlyOut(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    RasterTile64<true>(groupId, groupThreadId, groupIndex);
}

// ---- 7'. 書き込みと合成(64bit のアトミックが使えない機種。32bit のアトミックだけ)----
// 層に断片の中身を持てない(32bit に収まらない)ので、順序を保つ層は「深度の鍵 16bit | タイルの線分一覧の中の順位 16bit」だけを持ち、
// 色と被覆は合成のときに線分から計算し直す(同じ式・同じ入力なので、書いたときと同じ値になる)。
// あふれた断片は 64bit 版と同じ「順序に依らない和・積」。語ごとに独立な比較交換で足す(色の和 rgb / 透過率の積 / 不透明度の和。
// float のまま持つので 64bit 版より量子化が少ない)。あふれて押し出された断片が自分のものでなければ、鍵から計算し直す。
// 制約: 1 タイルの件数は 65536 まで(C++ 側が上限を切る)。同じ深度の鍵の断片の並びは、線分一覧の順(フレームごとに変わりうる)。
static const uint kHairSortedLayerCount32 = kHairLayerCount - 1;
static const uint kHairOverflowWords32 = 5;
groupshared uint gHairKeys32[kHairTilePixels * kHairSortedLayerCount32];
groupshared uint gHairOverflow32[kHairTilePixels * kHairOverflowWords32];

void AtomicAddFloat32(uint index, float value)
{
    uint expected = gHairOverflow32[index];
    for (uint attempt = 0; attempt < 256; ++attempt)
    {
        uint original;
        InterlockedCompareExchange(gHairOverflow32[index], expected, asuint(asfloat(expected) + value), original);
        if (original == expected)
        {
            return;
        }
        expected = original;
    }
}

void AtomicMultiplyFloat32(uint index, float value)
{
    uint expected = gHairOverflow32[index];
    for (uint attempt = 0; attempt < 256; ++attempt)
    {
        uint original;
        InterlockedCompareExchange(gHairOverflow32[index], expected, asuint(asfloat(expected) * value), original);
        if (original == expected)
        {
            return;
        }
        expected = original;
    }
}

// 鍵(順位)から断片の被覆と色(α 乗算済み)を計算し直す。
void RebuildFragment32(uint key, int2 pixel, uint entryOffset, float keepInverse, bool useSorted, out float coverage, out float3 color)
{
    RWByteAddressBuffer entries = (DescriptorHandle<RWByteAddressBuffer>)(useSorted ? gHair.sortedEntriesUav : gHair.entriesUav);
    const HairSegmentSetup g = SetupSegment(entries.Load((entryOffset + (key & 0xFFFFu)) * 4));
    float t;
    coverage = FragmentCoverage(g, pixel, keepInverse, t);
    float3 color0, color1;
    LoadSegmentColors(g, color0, color1);
    color = lerp(color0, color1, saturate(t)) * coverage;
}

struct HairLayerSink32 : IHairFragmentSink
{
    uint entryOffset;
    float keepInverse;
    bool useSorted;

    void Insert(uint pixelInTile, int2 pixel, uint entry, float z, float coverage, float3 color)
    {
        const uint own = (DepthKey(z) << 16) | (entry & 0xFFFFu);
        const uint base = pixelInTile * kHairSortedLayerCount32;
        uint carried = own;
        for (uint layer = 0; layer < kHairSortedLayerCount32 && carried != 0; ++layer)
        {
            uint previous;
            InterlockedMax(gHairKeys32[base + layer], carried, previous);
            carried = min(previous, carried);
        }
        if (carried == 0)
        {
            return;
        }
        float overflowCoverage = coverage;
        float3 overflowColor = color;
        if (carried != own)
        {
            RebuildFragment32(carried, pixel, entryOffset, keepInverse, useSorted, overflowCoverage, overflowColor);
        }
        const uint words = pixelInTile * kHairOverflowWords32;
        AtomicAddFloat32(words + 0, overflowColor.r);
        AtomicAddFloat32(words + 1, overflowColor.g);
        AtomicAddFloat32(words + 2, overflowColor.b);
        AtomicMultiplyFloat32(words + 3, 1.0 - overflowCoverage);
        AtomicAddFloat32(words + 4, overflowCoverage);
    }
};

void RasterTile32<let kEarlyOut : bool>(uint3 groupId, uint3 groupThreadId, uint groupIndex)
{
    uint count, entryOffset;
    float keepInverse;
    LoadTile(groupId.y * gHair.tilesX + groupId.x, count, entryOffset, keepInverse);
    const bool tileEmpty = count == 0u;

    if (!tileEmpty)
    {
        for (uint l = 0; l < kHairSortedLayerCount32; ++l)
        {
            gHairKeys32[groupIndex * kHairSortedLayerCount32 + l] = 0u;
        }
        const uint words = groupIndex * kHairOverflowWords32;
        gHairOverflow32[words + 0] = asuint(0.0);
        gHairOverflow32[words + 1] = asuint(0.0);
        gHairOverflow32[words + 2] = asuint(0.0);
        gHairOverflow32[words + 3] = asuint(1.0);
        gHairOverflow32[words + 4] = asuint(0.0);
    }
    // 奥行き順の周回(手前からの打ち切り)。useSorted はグループ内で一様(件数と定数だけで決まる)。
    // 打ち切りの無いエントリは共有メモリを参照しない(共有メモリが増えると占有率が落ちる)。
    const bool useSorted = kEarlyOut && UseSortedRounds(count);
    if (kEarlyOut)
    {
        PrepareSortedRounds(groupIndex, count, entryOffset, useSorted);
    }
    else
    {
        GroupMemoryBarrierWithGroupSync();
    }

    const int2 tileOrigin = int2(groupId.xy * kHairTileSize);
    const int2 tileLast = min(tileOrigin + int(kHairTileSize) - 1, int2(gHair.width, gHair.height) - 1);
    const uint2 outputPixel = groupId.xy * kHairTileSize + groupThreadId.xy;
    const bool pixelOutside = outputPixel.x >= gHair.width || outputPixel.y >= gHair.height;
    HairLayerSink32 sink;
    sink.entryOffset = entryOffset;
    sink.keepInverse = keepInverse;
    sink.useSorted = useSorted;
    const uint rounds = (count + kHairTilePixels - 1) / kHairTilePixels;
    bool countedOpaque = false;
    for (uint round = 0; round < rounds; ++round)
    {
        WriteTileFragments<HairLayerSink32, kEarlyOut>(sink, groupIndex, count, entryOffset, tileOrigin, tileLast, keepInverse, useSorted, round);
        GroupMemoryBarrierWithGroupSync();
        if (kEarlyOut && useSorted && round + 1 < rounds)
        {
            const float transmittance = asfloat(gHairPixelTransmittance[groupIndex]);
            if (NoteOpaqueAndCheckTile(groupIndex, countedOpaque, pixelOutside || transmittance < gHair.transmittanceCutoff))
            {
                NoteEarlyOut(groupIndex);
                break;
            }
        }
    }

    if (pixelOutside)
    {
        return;
    }
    HairResolve resolve = MakeHairResolve();
    if (!tileEmpty)
    {
        for (uint k = 0; k < kHairSortedLayerCount32; ++k)
        {
            const uint key = gHairKeys32[groupIndex * kHairSortedLayerCount32 + k];
            if (key == 0u)
            {
                break; // 手前から詰まっている
            }
            float coverage;
            float3 layerColor;
            RebuildFragment32(key, int2(outputPixel), entryOffset, keepInverse, useSorted, coverage, layerColor);
            resolve.Add(layerColor, 1.0 - coverage, key >> 16);
        }
        const uint words = groupIndex * kHairOverflowWords32;
        const float alphaSum = asfloat(gHairOverflow32[words + 4]);
        if (alphaSum > 0.0)
        {
            const float3 colorSum = float3(asfloat(gHairOverflow32[words + 0]), asfloat(gHairOverflow32[words + 1]),
                asfloat(gHairOverflow32[words + 2]));
            const float overflowTransmittance = asfloat(gHairOverflow32[words + 3]);
            resolve.Add(colorSum * ((1.0 - overflowTransmittance) / alphaSum), overflowTransmittance, 0u);
        }
    }
    StoreResolve(outputPixel, resolve);
}

[numthreads(kHairTileSize, kHairTileSize, 1)]
[shader("compute")]
void CsHairRaster32(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    RasterTile32<false>(groupId, groupThreadId, groupIndex);
}

[numthreads(kHairTileSize, kHairTileSize, 1)]
[shader("compute")]
void CsHairRaster32EarlyOut(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    RasterTile32<true>(groupId, groupThreadId, groupIndex);
}
