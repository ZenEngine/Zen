// SPD(単一パス・ミップチェーン生成)のエントリポイント群。コアは Zen.Core.Spd モジュール
// (FidelityFX SPD の移植。出自と移植方針は Spd.slang 冒頭を参照)。
// 1 ディスパッチで最大 12 mip(ソース 4096px 相当)を生成する。縮小演算別に Avg / Min / Max の 3 エントリ。
// Min / Max は Hi-Z(深度ピラミッド)や輝度ピラミッド用。
//
// C++ 側セットアップ(ffx_spd.h の ffxSpdSetup 相当):
//   const uint32_t xTiles = (width + 63) / 64, yTiles = (height + 63) / 64;  // 全面ダウンサンプル時
//   Dispatch(xTiles, yTiles, sliceCount);
//   mips            = min(floor(log2(max(width, height))), 12)   // 生成ミップ数(mip0 は含まない)
//   numWorkGroups   = xTiles * yTiles                            // スライスあたり
//   workGroupOffset = (0, 0)                                     // 部分矩形更新時は (left/64, top/64)。
//                                                                // その場合タイル数も矩形から求める(ffxSpdSetup 参照)
//   sourceIndex     = ソースの Texture2DArray SRV(非配列テクスチャは ArraySize=1 の配列ビューでよい)
//   atomicIndex     = sliceCount 個の uint を持つ RWByteAddressBuffer(idx*4 バイト)。初回使用前に 0 クリア必須
//                     (シェーダーが使用後に 0 へ戻すので毎フレームのクリアは不要)。mips <= 6 なら未使用
//   scratchIndex    = mip6 受け渡し用スクラッチ(RWByteAddressBuffer、uint 要素数 = sliceCount * 64 * 64 * 4)。
//                     クリア不要。mips <= 6 なら未使用(0 でよい)
//   mipUavIndices   = 出力 mip1..12 の RWTexture2DArray UAV インデックス。
//                     mipUavIndices[m >> 2][m & 3] = テクスチャ mip(m+1) の UAV(m = 0..mips-1)。未使用スロットは 0 でよい
//
// 制約・注意:
//  - テクスチャは ALLOW_UNORDERED_ACCESS かつ typed UAV store 可能なフォーマットであること。
//  - 4096px 超のソースは 1 パスで全ミップを生成できない(SPD の仕様。その場合は分割する)。
//  - 初段のソース読みは出力レベル 0 のグリッドをソースへスケーリング + 端クランプで写像する。
//    source = output * 2 のときは従来どおりの整数 2x2 読みと一致する。一致しない(Hi-Z の 2 冪化などで
//    ソースが非 2 冪の)場合、Avg は中心基準の 2x2(SpdSourceBase2x2)、Min / Max は出力テクセルの
//    被覆域と交差する**全ソーステクセル**(SpdSourceCoverage。縮小率 <= 2 なので最大 3x3)を畳む。
//    被覆域は 1 セルあたり最大 3 列/行に跨るため、2x2 固定読みだと端の列/行を取りこぼして
//    Hi-Z の不変条件(セル値 = セル内の全深度の min/max)が破れる(SSR の細シルエット素通り /
//    オクルージョンの過剰カリング)。範囲外 0 の混入もない(端クランプ)。
//  - FFX 原典は mip6 を globallycoherent UAV で受け渡すが、現行 Slang(2026.5.2)は bindless
//    (DescriptorHandle)リソースに coherent 修飾を付けられない(付けても黙って落ちることを確認済み)。
//    このため mip6 の WG 間受け渡しはアトミック演算(キャッシュをバイパスしデバイスコヒーレント保証)で
//    スクラッチバッファを経由する。Slang が対応したら scratchIndex を廃止して原典方式に戻せる。

import ZnShaders.Core.Spd;

// パス定数(b2)。C++ は生成ミラー(.g.h)を充填し SetPassConstants で供給する。
struct SpdPassConstants
{
    uint mips;            // 生成するミップ数(1..12)
    uint numWorkGroups;   // スライスあたりのワークグループ総数
    uint2 workGroupOffset; // 部分矩形更新時のタイルオフセット(全面なら 0,0)

    uint sourceIndex;     // ソース(Texture2DArray<float4> SRV)
    uint atomicIndex;     // グローバルアトミックカウンタ(RWByteAddressBuffer、uint 要素数 = スライス数)
    uint scratchIndex;    // mip6 受け渡しスクラッチ(RWByteAddressBuffer、uint 要素数 = スライス数 * 64*64*4)
    uint pad0;            // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)

    float2 sourceScale;   // 出力グリッド → ソースの写像スケール(= sourceSize / (outputSize * 2)。一致時は 1)
    uint2 sourceMax;      // ソースの最終テクセル(= sourceSize - 1。端クランプ用)

    uint4 mipUavIndices[3]; // 出力 mip1..12 の UAV インデックス(4 個ずつパック)
};
ConstantBuffer<SpdPassConstants> gSpdConstants : register(b2);

//----------------------------------------------------------------------------------------------------------------
// ISpdClient 実装(リソースアクセスは Avg / Min / Max で共通。Reduce4 だけ差し替える)

// タイル内中間値(16x16)。バンクコンフリクト緩和のため FFX と同じくチャンネル別配列。
groupshared float gSpdIntermediateR[16][16];
groupshared float gSpdIntermediateG[16][16];
groupshared float gSpdIntermediateB[16][16];
groupshared float gSpdIntermediateA[16][16];
// アトミックカウンタの旧値(スレッド 0 が読み、バリア後に全スレッドが参照する)
groupshared uint gSpdCounter;

uint SpdGetMipUavIndex(uint mip)
{
    return gSpdConstants.mipUavIndices[mip >> 2][mip & 3];
}

// ソース 1 テクセルのロード。2x2 の縮小は各クライアントの LoadSource2x2 が自分の Reduce4 で行う。
float4 SpdLoadSourceTexel(uint2 p, uint slice)
{
    Texture2DArray<float4> src = (DescriptorHandle<Texture2DArray<float4>>)gSpdConstants.sourceIndex;
    return src.Load(int4(p, slice, 0));
}

// 出力レベル 0 のテクセル(base = テクセル * 2)の中心を挟むソース 2x2 の起点と 2 つ目の座標(Avg 用)。
// 出力グリッドをソースへスケーリングし(sourceScale。一致時は base そのまま)、端はクランプで
// エッジ複製する。範囲外読みの 0 が混入しない。非 2 冪ソースでは被覆域(最大 3 テクセル幅)の
// 端を読まないことがある = 平均としては十分だが min/max の保守性は無い(Min / Max は SpdSourceCoverage)。
void SpdSourceBase2x2(uint2 base, out uint2 p0, out uint2 p1)
{
    // (テクセル + 0.5) * 縮小率 = ソース上の中心。中心を挟む 2x2 の起点 = floor(中心 - 0.5)。
    const float2 center = (float2(base) + 1.0) * gSpdConstants.sourceScale;
    const int2 srcMax = int2(gSpdConstants.sourceMax);
    p0 = uint2(clamp(int2(floor(center - 0.5)), int2(0, 0), srcMax));
    p1 = uint2(min(int2(p0) + int2(1, 1), srcMax));
}

// 上記写像で 4 テクセルを読む(縮小は呼び出し側の Reduce4)。
void SpdLoadSource2x2Texels(uint2 base, uint slice, out float4 v0, out float4 v1, out float4 v2, out float4 v3)
{
    uint2 p0, p1;
    SpdSourceBase2x2(base, p0, p1);
    v0 = SpdLoadSourceTexel(uint2(p0.x, p0.y), slice);
    v1 = SpdLoadSourceTexel(uint2(p0.x, p1.y), slice);
    v2 = SpdLoadSourceTexel(uint2(p1.x, p0.y), slice);
    v3 = SpdLoadSourceTexel(uint2(p1.x, p1.y), slice);
}

// 出力レベル 0 のテクセル(base = テクセル * 2)の被覆域 [base, base+2) * sourceScale と交差する
// ソーステクセルの閉区間 [lo, hi]。一致時(sourceScale = 1)は base..base+1 の 2x2 と同一。
// 縮小率 <= 2(SpdPass::AddPass の前提)なので各軸最大 3 テクセル。端はクランプ。
void SpdSourceCoverage(uint2 base, out int2 lo, out int2 hi)
{
    const float2 start = float2(base) * gSpdConstants.sourceScale;
    const float2 end = (float2(base) + 2.0) * gSpdConstants.sourceScale;
    const int2 srcMax = int2(gSpdConstants.sourceMax);
    lo = clamp(int2(floor(start)), int2(0, 0), srcMax);
    hi = clamp(int2(ceil(end)) - int2(1, 1), lo, srcMax);
}

// Min / Max 縮小の初段: 被覆域と交差する全ソーステクセルを reduce で畳む(保守的 = 取りこぼしなし)。
// reduce は min または max。
float4 SpdReduceSourceCoverage(uint2 base, uint slice, bool useMin)
{
    int2 lo, hi;
    SpdSourceCoverage(base, lo, hi);
    float4 result = SpdLoadSourceTexel(uint2(lo), slice); // 先頭テクセルで初期化(下のループは先頭を読み直さない)
    [loop]
    for (int y = lo.y; y <= hi.y; ++y)
    {
        [loop]
        for (int x = (y == lo.y) ? lo.x + 1 : lo.x; x <= hi.x; ++x)
        {
            const float4 v = SpdLoadSourceTexel(uint2(x, y), slice);
            result = useMin ? min(result, v) : max(result, v);
        }
    }
    return result;
}

// mip6 スクラッチの要素インデックス(mip6 は最大 64x64、texel あたり RGBA の 4 要素)
uint SpdScratchIndex(uint2 p, uint slice, uint channel)
{
    return ((slice * 64 + p.y) * 64 + p.x) * 4 + channel;
}

void SpdStoreImpl(int2 p, float4 value, uint mip, uint slice)
{
    RWTexture2DArray<float4> tex = (DescriptorHandle<RWTexture2DArray<float4>>)SpdGetMipUavIndex(mip);
    tex[uint3(p, slice)] = value;

    // mip6 は最終ワークグループが他ワークグループの書き込みを読む。bindless では coherent 修飾が
    // 使えないため(ファイル冒頭コメント参照)、受け渡し分はアトミック交換でスクラッチへも書く。
    if (mip == 5 && gSpdConstants.mips > 6)
    {
        RWByteAddressBuffer scratch = (DescriptorHandle<RWByteAddressBuffer>)gSpdConstants.scratchIndex;
        uint old;
        scratch.InterlockedExchange(SpdScratchIndex(uint2(p), slice, 0) * 4, asuint(value.x), old);
        scratch.InterlockedExchange(SpdScratchIndex(uint2(p), slice, 1) * 4, asuint(value.y), old);
        scratch.InterlockedExchange(SpdScratchIndex(uint2(p), slice, 2) * 4, asuint(value.z), old);
        scratch.InterlockedExchange(SpdScratchIndex(uint2(p), slice, 3) * 4, asuint(value.w), old);
    }
}

float4 SpdLoadMip5Impl(int2 p, uint slice)
{
    // アトミック RMW(+0)で読むことでキャッシュを介さず他ワークグループの書き込みを見る
    RWByteAddressBuffer scratch = (DescriptorHandle<RWByteAddressBuffer>)gSpdConstants.scratchIndex;
    uint4 raw;
    scratch.InterlockedAdd(SpdScratchIndex(uint2(p), slice, 0) * 4, 0, raw.x);
    scratch.InterlockedAdd(SpdScratchIndex(uint2(p), slice, 1) * 4, 0, raw.y);
    scratch.InterlockedAdd(SpdScratchIndex(uint2(p), slice, 2) * 4, 0, raw.z);
    scratch.InterlockedAdd(SpdScratchIndex(uint2(p), slice, 3) * 4, 0, raw.w);
    return asfloat(raw);
}

float4 SpdLoadIntermediateImpl(uint x, uint y)
{
    return float4(gSpdIntermediateR[x][y], gSpdIntermediateG[x][y], gSpdIntermediateB[x][y], gSpdIntermediateA[x][y]);
}

void SpdStoreIntermediateImpl(uint x, uint y, float4 value)
{
    gSpdIntermediateR[x][y] = value.x;
    gSpdIntermediateG[x][y] = value.y;
    gSpdIntermediateB[x][y] = value.z;
    gSpdIntermediateA[x][y] = value.w;
}

void SpdIncreaseAtomicCounterImpl(uint slice)
{
    // アトミック演算なので coherent 修飾なしでもデバイス全体で一貫する
    RWByteAddressBuffer atomicBuf = (DescriptorHandle<RWByteAddressBuffer>)gSpdConstants.atomicIndex;
    atomicBuf.InterlockedAdd(slice * 4, 1, gSpdCounter);
}

void SpdResetAtomicCounterImpl(uint slice)
{
    // 次ディスパッチの InterlockedAdd から確実に見えるよう、リセットもアトミックで行う
    RWByteAddressBuffer atomicBuf = (DescriptorHandle<RWByteAddressBuffer>)gSpdConstants.atomicIndex;
    uint old;
    atomicBuf.InterlockedExchange(slice * 4, 0, old);
}

// 平均(通常のカラーミップチェーン)
struct SpdAvgClient : ISpdClient
{
    float4 Reduce4(float4 v0, float4 v1, float4 v2, float4 v3) { return (v0 + v1 + v2 + v3) * 0.25; }

    float4 LoadSource2x2(uint2 base, uint slice)
    {
        float4 v0, v1, v2, v3;
        SpdLoadSource2x2Texels(base, slice, v0, v1, v2, v3);
        return Reduce4(v0, v1, v2, v3);
    }
    float4 LoadMip5(int2 p, uint slice) { return SpdLoadMip5Impl(p, slice); }
    void Store(int2 p, float4 value, uint mip, uint slice) { SpdStoreImpl(p, value, mip, slice); }
    float4 LoadIntermediate(uint x, uint y) { return SpdLoadIntermediateImpl(x, y); }
    void StoreIntermediate(uint x, uint y, float4 value) { SpdStoreIntermediateImpl(x, y, value); }
    void IncreaseAtomicCounter(uint slice) { SpdIncreaseAtomicCounterImpl(slice); }
    uint GetAtomicCounter() { return gSpdCounter; }
    void ResetAtomicCounter(uint slice) { SpdResetAtomicCounterImpl(slice); }
}

// 最小値(reversed-Z の Hi-Z など)
struct SpdMinClient : ISpdClient
{
    float4 Reduce4(float4 v0, float4 v1, float4 v2, float4 v3) { return min(min(v0, v1), min(v2, v3)); }

    // 被覆域の全テクセルを畳む(非 2 冪ソースでも保守的。SpdSourceCoverage 参照)。
    float4 LoadSource2x2(uint2 base, uint slice) { return SpdReduceSourceCoverage(base, slice, true); }
    float4 LoadMip5(int2 p, uint slice) { return SpdLoadMip5Impl(p, slice); }
    void Store(int2 p, float4 value, uint mip, uint slice) { SpdStoreImpl(p, value, mip, slice); }
    float4 LoadIntermediate(uint x, uint y) { return SpdLoadIntermediateImpl(x, y); }
    void StoreIntermediate(uint x, uint y, float4 value) { SpdStoreIntermediateImpl(x, y, value); }
    void IncreaseAtomicCounter(uint slice) { SpdIncreaseAtomicCounterImpl(slice); }
    uint GetAtomicCounter() { return gSpdCounter; }
    void ResetAtomicCounter(uint slice) { SpdResetAtomicCounterImpl(slice); }
}

// 最大値(標準 Z の Hi-Z など)
struct SpdMaxClient : ISpdClient
{
    float4 Reduce4(float4 v0, float4 v1, float4 v2, float4 v3) { return max(max(v0, v1), max(v2, v3)); }

    // 被覆域の全テクセルを畳む(非 2 冪ソースでも保守的。SpdSourceCoverage 参照)。
    float4 LoadSource2x2(uint2 base, uint slice) { return SpdReduceSourceCoverage(base, slice, false); }
    float4 LoadMip5(int2 p, uint slice) { return SpdLoadMip5Impl(p, slice); }
    void Store(int2 p, float4 value, uint mip, uint slice) { SpdStoreImpl(p, value, mip, slice); }
    float4 LoadIntermediate(uint x, uint y) { return SpdLoadIntermediateImpl(x, y); }
    void StoreIntermediate(uint x, uint y, float4 value) { SpdStoreIntermediateImpl(x, y, value); }
    void IncreaseAtomicCounter(uint slice) { SpdIncreaseAtomicCounterImpl(slice); }
    uint GetAtomicCounter() { return gSpdCounter; }
    void ResetAtomicCounter(uint slice) { SpdResetAtomicCounterImpl(slice); }
}

//----------------------------------------------------------------------------------------------------------------
// エントリポイント。Dispatch(xTiles, yTiles, sliceCount)

// アトミックカウンタ(atomicIndex)の初回ゼロ初期化。SPD 本体は使用後に 0 へ戻すので、
// バッファ生成直後の未定義値を消すために各カウンタ用バッファにつき一度だけ実行すればよい。
// バッファは固定 64 スロット(= 対応スライス上限)で確保する前提なので全域をクリアする。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsSpdClearAtomic(uint threadId : SV_DispatchThreadID)
{
    RWByteAddressBuffer atomicBuf = (DescriptorHandle<RWByteAddressBuffer>)gSpdConstants.atomicIndex;
    atomicBuf.Store(threadId * 4, 0);
}

[numthreads(256, 1, 1)]
[shader("compute")]
void CsSpdDownsampleAvg(uint3 workGroupId : SV_GroupID, uint localThreadIndex : SV_GroupIndex)
{
    SpdAvgClient client;
    SpdDownsample(client, workGroupId.xy + gSpdConstants.workGroupOffset, localThreadIndex,
                  gSpdConstants.mips, gSpdConstants.numWorkGroups, workGroupId.z);
}

[numthreads(256, 1, 1)]
[shader("compute")]
void CsSpdDownsampleMin(uint3 workGroupId : SV_GroupID, uint localThreadIndex : SV_GroupIndex)
{
    SpdMinClient client;
    SpdDownsample(client, workGroupId.xy + gSpdConstants.workGroupOffset, localThreadIndex,
                  gSpdConstants.mips, gSpdConstants.numWorkGroups, workGroupId.z);
}

[numthreads(256, 1, 1)]
[shader("compute")]
void CsSpdDownsampleMax(uint3 workGroupId : SV_GroupID, uint localThreadIndex : SV_GroupIndex)
{
    SpdMaxClient client;
    SpdDownsample(client, workGroupId.xy + gSpdConstants.workGroupOffset, localThreadIndex,
                  gSpdConstants.mips, gSpdConstants.numWorkGroups, workGroupId.z);
}
