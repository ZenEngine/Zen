// VisBuffer コンピュートリゾルブの**画素分類(ビニング)**。エンジン専用(cook 済みマテリアルは読まない = Passes/ に置く)。
//
// 目的: 同じリゾルブシェーダ(= マテリアルバケット)の画素を 128×128px タイル単位で 2×2 quad ごとに詰め、
// バケットごとに 1 回の DispatchIndirect で「満杯の wave」(64 レーン = 16 quad)を回す。
//   1. CsResolveBinClear       : (バケット, タイル)カウンタのクリア
//   2. CsResolveBinCount       : 1 スレッド = 1 quad。quad 内の画素を(バケット, カバレッジ)に分け、(バケット, タイル)
//                                カウンタから順位を取る(wave 内の同じバケットは 1 回のアトミックに束ねる)。
//                                G-Buffer には触らない(背景は RTV クリア済み = VisBufferResolvePass::CreateTargets /
//                                レガシー描画のクリア。RT 兼 UAV の資源を最初に UAV で書くと旧デバッグ層が ERROR 1422 を出す)。
//   3. CsResolveBinScanTiles   : バケットごとにタイル方向の排他プレフィックス(1 グループ = 1 バケット)
//   4. CsResolveBinScanBuckets : バケット方向の排他プレフィックス → {先頭, quad 数} と DispatchIndirect 引数
//   5. CsResolveBinScatter     : quad コマンドを「バケット → タイル → 順位」の位置へ書く
// 画素 → バケットの対応と quad コマンドの形式は VisBufferResolveQuad モジュール(リゾルブと共有)。
//
// レガシー描画(非メッシュレットの G-Buffer ラスタ)は**リゾルブより前**に同じ G-Buffer / 深度へ描く
// (リゾルブを async compute でシャドウと重ねるため = リゾルブの後ろにグラフィックスの G-Buffer 書き込みを残さない)。
// レガシーが勝った画素は深度が変わる(Greater テスト = 同値は負け)ので、ラスタ直後に写した深度と
// 厳密に比べて除外する(CsResolveBinCaptureDepth → CsResolveBinMarkLegacy)。比較はグラフィックスキューで
// **マスクへ焼いてから**分類へ渡す: 深度の読み合併は readOnly DSV を含むと direct キュー専用レイアウトになり、
// async compute から深度を直接読めないため(分類以降が触るのはマスク・payload・G-Buffer だけ)。
import ZnShaders.Shading.VisBufferResolveQuad; // quad コマンド / スロット参照(リゾルブと共有。cbuffer なし)
import ZnShaders.Scene.MeshletGpuScene;

struct VisBufferResolveBinConstants
{
    uint visBufferSrv;       // Texture2D<uint>(payload。0 = 空)
    uint visibleListSrv;     // raw: uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;       // MeshletInstanceGpu 配列
    uint slotsSrv;           // スロットテーブル(8B {paramOffset, bucketWord})

    uint width;
    uint height;
    uint quadsX;             // ceil(width / 2)
    uint quadsY;

    uint tilesX;             // ceil(width / 128)
    uint tileCount;
    uint bucketCount;        // バケット数(カウンタ表は bucketCount × tileCount)
    uint countsUav;          // RW raw: uint[bucket * tileCount + tile](Count が加算 / ScanTiles が読む)

    uint countsSrv;          // raw: 同上(読み)
    uint tileOffsetsUav;     // RW raw: uint[bucket * tileCount + tile](バケット内の quad 先頭)
    uint tileOffsetsSrv;
    uint bucketInfoUav;      // RW raw: uint2[bucket] {先頭, quad 数}

    uint bucketInfoSrv;
    uint dispatchArgsUav;    // RW raw: uint3[bucket](DispatchIndirect のグループ数)
    uint quadEntriesUav;     // RW raw: uint[quad * 4 + k](順位 | カバレッジ<<12 | バケット<<16。番兵 = 0xFFFFFFFF)
    uint quadEntriesSrv;

    uint quadListUav;        // RW raw: uint[](詰めた quad コマンド)
    uint depthSrv;           // Texture2D<float>(CaptureDepth / MarkLegacy が読む深度)
    uint legacyMaskSrv;      // Texture2D<float>(MarkLegacy の結果。非 0 = レガシーが勝った画素。0xFFFFFFFF = レガシー描画なし)
    uint legacyMaskUav;      // RWTexture2D<float>(CaptureDepth の書き先 = MarkLegacy が同じ画素を in-place でマスクへ書き換える)

    // 二相オクルージョンの相2 専用 payload(相2 がレガシー描画の後に深度勝ちした画素だけ非 0。MarkLegacy が読む)。
    // 0xFFFFFFFF = 相2 なし。深度が変わっていても相2 が勝った画素はレガシーではない(リゾルブ対象)。
    uint phase2PayloadSrv;
    uint meshesSrv;          // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<VisBufferResolveBinConstants> gBin : register(b2);

static const uint kTileSizePixels = 128;
static const uint kTileSizeQuads = kTileSizePixels / 2;
static const uint kEntryNone = 0xFFFFFFFFu;
static const uint kScanGroupSize = 256;

[numthreads(64, 1, 1)]
[shader("compute")]
void CsResolveBinClear(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x < gBin.bucketCount * gBin.tileCount)
    {
        RWByteAddressBuffer counts = (DescriptorHandle<RWByteAddressBuffer>)gBin.countsUav;
        counts.Store(dtid.x * 4, 0u);
    }
}

/** ラスタ直後(レガシー描画の前)の深度を写す。レガシーが勝った画素の判定用(CsResolveBinMarkLegacy)。 */
[numthreads(8, 8, 1)]
[shader("compute")]
void CsResolveBinCaptureDepth(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x < gBin.width && dtid.y < gBin.height)
    {
        Texture2D<float> depth = (DescriptorHandle<Texture2D<float>>)gBin.depthSrv;
        RWTexture2D<float> captured = (DescriptorHandle<RWTexture2D<float>>)gBin.legacyMaskUav;
        captured[dtid.xy] = depth.Load(int3(int2(dtid.xy), 0));
    }
}

/**
* レガシー描画(と二相の相2)の後: 写した深度と現在の深度を比べ、**同じテクスチャを in-place で**マスクへ書き換える
* (1 = レガシーが勝った画素 / 0 = それ以外)。Greater テストで勝った画素だけ深度が変わる(同値は負け)= 厳密比較でよい。
* 二相では相2 の勝ちも深度を変えるので、相2 の payload がある画素はレガシーではない(相2 はレガシー深度込みでテスト済み)。
*/
[numthreads(8, 8, 1)]
[shader("compute")]
void CsResolveBinMarkLegacy(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gBin.width || dtid.y >= gBin.height)
    {
        return;
    }
    Texture2D<float> depth = (DescriptorHandle<Texture2D<float>>)gBin.depthSrv;
    RWTexture2D<float> mask = (DescriptorHandle<RWTexture2D<float>>)gBin.legacyMaskUav;
    bool legacyWon = asuint(depth.Load(int3(int2(dtid.xy), 0))) != asuint(mask[dtid.xy]);
    if (legacyWon && gBin.phase2PayloadSrv != 0xFFFFFFFFu)
    {
        Texture2D<uint> phase2 = (DescriptorHandle<Texture2D<uint>>)gBin.phase2PayloadSrv;
        legacyWon = phase2.Load(int3(int2(dtid.xy), 0)) == 0;
    }
    mask[dtid.xy] = legacyWon ? 1.0 : 0.0;
}

/** 画素のバケット(リゾルブ対象外 = kEntryNone: 画面外 / レガシーが勝った画素 / 背景)。 */
uint ClassifyPixel(uint2 pixel)
{
    if (pixel.x >= gBin.width || pixel.y >= gBin.height)
    {
        return kEntryNone;
    }
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gBin.visBufferSrv;
    const uint payload = visBuffer.Load(int3(int2(pixel), 0));
    bool legacyWon = false;
    if (gBin.legacyMaskSrv != 0xFFFFFFFFu)
    {
        Texture2D<float> legacyMask = (DescriptorHandle<Texture2D<float>>)gBin.legacyMaskSrv;
        legacyWon = legacyMask.Load(int3(int2(pixel), 0)) != 0.0; // CsResolveBinMarkLegacy の結果
    }
    if (legacyWon)
    {
        return kEntryNone; // レガシー描画の画素(G-Buffer はレガシーが書き済み)
    }
    if (payload == 0)
    {
        return kEntryNone; // 背景(G-Buffer はクリア値のまま)
    }
    const uint bucket = MeshletSlotBucket(FetchResolveSlotRecordFrom(
        gBin.visibleListSrv, gBin.instancesSrv, gBin.meshesSrv, gBin.slotsSrv, payload - 1).y);
    return bucket < gBin.bucketCount ? bucket : kEntryNone;
}

/**
* 1 スレッド = 1 quad(8×8 スレッド = 16×16px。128px タイルの中に収まる = グループ内でタイルは一様)。
* quad の(バケット, カバレッジ)ごとに (バケット, タイル) カウンタから順位を取る。
*/
[numthreads(8, 8, 1)]
[shader("compute")]
void CsResolveBinCount(uint3 dtid : SV_DispatchThreadID)
{
    const bool inside = dtid.x < gBin.quadsX && dtid.y < gBin.quadsY;
    uint buckets[4];
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        buckets[i] = inside ? ClassifyPixel(dtid.xy * 2 + VisBufferResolveQuadPixelOffset(i)) : kEntryNone;
    }
    // quad 内の異なるバケットを列挙(最大 4)。カバレッジ = 同じバケットの画素のビット。
    uint entryBucket[4];
    uint entryMask[4];
    uint entryCount = 0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        if (buckets[i] == kEntryNone)
        {
            continue;
        }
        bool merged = false;
        for (uint k = 0; k < entryCount; ++k)
        {
            if (entryBucket[k] == buckets[i])
            {
                entryMask[k] |= 1u << i;
                merged = true;
            }
        }
        if (!merged)
        {
            entryBucket[entryCount] = buckets[i];
            entryMask[entryCount] = 1u << i;
            ++entryCount;
        }
    }

    // 順位の割り当て: wave 内で同じバケットのエントリを束ねて (バケット, タイル) カウンタへ 1 回だけ加算する
    // (タイルはグループ内で一様)。先頭レーンのバケットを基準に、一致したレーンが 1 エントリずつ進む。
    const uint tile = (dtid.x / kTileSizeQuads) + (dtid.y / kTileSizeQuads) * gBin.tilesX;
    RWByteAddressBuffer counts = (DescriptorHandle<RWByteAddressBuffer>)gBin.countsUav;
    uint entryRank[4];
    uint next = 0;
    while (WaveActiveAnyTrue(next < entryCount))
    {
        if (next < entryCount)
        {
            const uint bucket = entryBucket[next];
            const uint leader = WaveReadLaneFirst(bucket);
            if (bucket == leader)
            {
                const uint count = WaveActiveCountBits(true);
                const uint prefix = WavePrefixCountBits(true);
                uint base = 0;
                if (prefix == 0)
                {
                    counts.InterlockedAdd((leader * gBin.tileCount + tile) * 4, count, base);
                }
                entryRank[next] = WaveReadLaneFirst(base) + prefix;
                ++next;
            }
        }
    }

    if (!inside)
    {
        return;
    }
    RWByteAddressBuffer entries = (DescriptorHandle<RWByteAddressBuffer>)gBin.quadEntriesUav;
    const uint quadLinear = dtid.y * gBin.quadsX + dtid.x;
    for (uint k = 0; k < entryCount; ++k)
    {
        entries.Store((quadLinear * 4 + k) * 4, entryRank[k] | (entryMask[k] << 12) | (entryBucket[k] << 16));
    }
    if (entryCount < 4)
    {
        entries.Store((quadLinear * 4 + entryCount) * 4, kEntryNone); // 読み手はここで止まる
    }
}

groupshared uint gScan[kScanGroupSize];

/** グループ内の排他プレフィックス(Hillis-Steele)。total = グループ合計。 */
uint GroupExclusiveScan(uint value, uint lane, out uint total)
{
    gScan[lane] = value;
    GroupMemoryBarrierWithGroupSync();
    for (uint offset = 1; offset < kScanGroupSize; offset <<= 1)
    {
        const uint add = lane >= offset ? gScan[lane - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gScan[lane] += add;
        GroupMemoryBarrierWithGroupSync();
    }
    const uint inclusive = gScan[lane];
    total = gScan[kScanGroupSize - 1];
    GroupMemoryBarrierWithGroupSync(); // 次の呼び出しが gScan を上書きする前に全員が読み終える
    return inclusive - value;
}

/** 1 グループ = 1 バケット: タイル方向の排他プレフィックス(バケット内の quad 先頭)と quad 総数。 */
[numthreads(kScanGroupSize, 1, 1)]
[shader("compute")]
void CsResolveBinScanTiles(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint bucket = groupId.x;
    const uint lane = groupThreadId.x;
    ByteAddressBuffer counts = (DescriptorHandle<ByteAddressBuffer>)gBin.countsSrv;
    RWByteAddressBuffer offsets = (DescriptorHandle<RWByteAddressBuffer>)gBin.tileOffsetsUav;
    uint carry = 0;
    for (uint first = 0; first < gBin.tileCount; first += kScanGroupSize)
    {
        const uint tile = first + lane;
        const uint value = tile < gBin.tileCount ? counts.Load((bucket * gBin.tileCount + tile) * 4) : 0u;
        uint total;
        const uint exclusive = GroupExclusiveScan(value, lane, total);
        if (tile < gBin.tileCount)
        {
            offsets.Store((bucket * gBin.tileCount + tile) * 4, carry + exclusive);
        }
        carry += total;
    }
    if (lane == 0)
    {
        RWByteAddressBuffer info = (DescriptorHandle<RWByteAddressBuffer>)gBin.bucketInfoUav;
        info.Store(bucket * 8 + 4, carry); // quad 数(先頭は ScanBuckets が書く)
    }
}

/** 1 グループ: バケット方向の排他プレフィックス → {先頭, quad 数} と DispatchIndirect 引数。 */
[numthreads(kScanGroupSize, 1, 1)]
[shader("compute")]
void CsResolveBinScanBuckets(uint3 groupThreadId : SV_GroupThreadID)
{
    const uint lane = groupThreadId.x;
    RWByteAddressBuffer info = (DescriptorHandle<RWByteAddressBuffer>)gBin.bucketInfoUav;
    RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gBin.dispatchArgsUav;
    uint carry = 0;
    for (uint first = 0; first < gBin.bucketCount; first += kScanGroupSize)
    {
        const uint bucket = first + lane;
        const uint quads = bucket < gBin.bucketCount ? info.Load(bucket * 8 + 4) : 0u;
        uint total;
        const uint exclusive = GroupExclusiveScan(quads, lane, total);
        if (bucket < gBin.bucketCount)
        {
            info.Store(bucket * 8, carry + exclusive);
            const uint groups = (quads + kVisBufferResolveQuadsPerGroup - 1) / kVisBufferResolveQuadsPerGroup;
            args.Store3(bucket * 12, uint3(groups, 1, 1));
        }
        carry += total;
    }
}

/** 1 スレッド = 1 quad: quad コマンドを「バケット先頭 + タイル先頭 + 順位」へ書く。 */
[numthreads(8, 8, 1)]
[shader("compute")]
void CsResolveBinScatter(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gBin.quadsX || dtid.y >= gBin.quadsY)
    {
        return;
    }
    const uint tile = (dtid.x / kTileSizeQuads) + (dtid.y / kTileSizeQuads) * gBin.tilesX;
    ByteAddressBuffer entries = (DescriptorHandle<ByteAddressBuffer>)gBin.quadEntriesSrv;
    ByteAddressBuffer offsets = (DescriptorHandle<ByteAddressBuffer>)gBin.tileOffsetsSrv;
    ByteAddressBuffer info = (DescriptorHandle<ByteAddressBuffer>)gBin.bucketInfoSrv;
    RWByteAddressBuffer quadList = (DescriptorHandle<RWByteAddressBuffer>)gBin.quadListUav;
    const uint quadLinear = dtid.y * gBin.quadsX + dtid.x;
    for (uint k = 0; k < 4; ++k)
    {
        const uint entry = entries.Load((quadLinear * 4 + k) * 4);
        if (entry == kEntryNone)
        {
            break;
        }
        const uint rank = entry & 0xFFFu;
        const uint coverage = (entry >> 12) & 0xFu;
        const uint bucket = entry >> 16;
        const uint index = info.Load(bucket * 8) + offsets.Load((bucket * gBin.tileCount + tile) * 4) + rank;
        quadList.Store(index * 4, VisBufferResolvePackQuadCommand(dtid.xy, coverage));
    }
}
