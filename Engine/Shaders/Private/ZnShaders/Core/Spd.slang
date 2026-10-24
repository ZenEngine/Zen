// Zen.Core.Spd — AMD FidelityFX Single Pass Downsampler (SPD) の Slang 移植。
// 1 ディスパッチでテクスチャの全ミップチェーン(最大 12 段 = 4096px)を生成する。
//
// ベース: FidelityFX SDK v1.1.4 の spd/ffx_spd.h(MIT、Copyright (C) 2024 Advanced Micro Devices, Inc.)。
// 旧スタンドアロン版(FidelityFX-SPD リポジトリの ffx_spd.h)は ffx_a.h のマクロ体系に依存する
// 古い系譜のため、整理済みの SDK 版をベースにした。
//
// 移植方針:
//  - コールバック(プリプロセッサでの関数差し替え)は ISpdClient インターフェイス + ジェネリクスに置換。
//  - FFX_GLSL / FFX_HLSL の分岐は Slang の QuadReadAcross* に一本化。Slang がターゲットごとの
//    quad 命令(DXIL quad op / SPIR-V subgroup quad / Metal quadgroup)へ落とすため、
//    DX12 以外(Vulkan / Metal / コンシューマー機)にもこのコードのまま出せる。
//  - FFX_SPD_NO_WAVE_OPERATIONS(LDS フォールバック)は SpdDownsampleNoWave として温存。
//    quad 演算が使えないターゲットではエントリポイント側で呼び分ける。
//  - FP16 パック版(SpdDownsampleH)は未移植。必要になったら同じ構造で追加する。
//
// アルゴリズム概要: 各ワークグループ(256 スレッド)がソースの 64x64 タイルを担当し mip1..6 を生成。
// グローバルアトミックカウンタで「最後に完走したワークグループ」だけが生き残り、
// mip6(最大 64x64)から mip7..12 を続けて生成する。mip6 の受け渡しがあるため、
// mip==5 の Store / LoadMip5 はグローバルコヒーレントなビューを通す必要がある。
module "ZnShaders.Core.Spd";

// 1 ディスパッチで生成できる最大ミップ数(64x64 タイル 1 段 = 6 mip の 2 段重ね)。
public static const uint SPD_MAX_MIP_LEVELS = 12;

// リソースアクセスと縮小演算の差し替え点(FFX の Spd* コールバック群に相当)。
// 実装側の要件:
//  - Store の mip==5 と LoadMip5 は globallycoherent なビューを通すこと
//    (最終ワークグループが他ワークグループの書き込みを読むため)。
//  - Intermediate は 16x16 の groupshared ストレージ。
//  - IncreaseAtomicCounter はインクリメント前の値を保持し、GetAtomicCounter で返すこと
//    (localInvocationIndex==0 のスレッドからのみ呼ばれる。groupshared に置くのが定石)。
public interface ISpdClient
{
    // ソース画像の base 起点 2x2 を Reduce4 で縮小した値を返す。
    // 範囲外を厳密に扱いたい場合は clamp サンプラの SampleLevel(FFX の線形サンプラモード相当)で実装してよい。
    float4 LoadSource2x2(uint2 base, uint slice);
    // mip==5 で Store した値のロード(グローバルコヒーレント必須)。
    float4 LoadMip5(int2 p, uint slice);
    // 出力ミップへの書き込み。mip は 0 始まり(mip0 = ソースの次のミップ = テクスチャの mip1)。
    void Store(int2 p, float4 value, uint mip, uint slice);
    // 2x2 の縮小演算(平均 / min / max など)。
    float4 Reduce4(float4 v0, float4 v1, float4 v2, float4 v3);
    float4 LoadIntermediate(uint x, uint y);
    void StoreIntermediate(uint x, uint y, float4 value);
    void IncreaseAtomicCounter(uint slice);
    uint GetAtomicCounter();
    void ResetAtomicCounter(uint slice);
}

//----------------------------------------------------------------------------------------------------------------
// スレッド番号のスウィズル(ffxRemapForWaveReduction 相当)

uint SpdBitfieldExtract(uint src, uint off, uint bits)
{
    const uint mask = (1u << bits) - 1u;
    return (src >> off) & mask;
}

uint SpdBitfieldInsertMask(uint src, uint ins, uint bits)
{
    const uint mask = (1u << bits) - 1u;
    return (ins & mask) | (src & (~mask));
}

// 1D スレッド番号 → 8x8 内の 2x2 quad が連続レーンになるモートン風配置。
// quad 演算(連続 4 レーン)がそのまま 2x2 テクセルの縮小になるための前提。
uint2 SpdRemapForWaveReduction(uint a)
{
    return uint2(
        SpdBitfieldInsertMask(SpdBitfieldExtract(a, 2u, 3u), a, 1u),
        SpdBitfieldInsertMask(SpdBitfieldExtract(a, 3u, 3u), SpdBitfieldExtract(a, 1u, 2u), 2u));
}

void SpdWorkgroupShuffleBarrier()
{
    GroupMemoryBarrierWithGroupSync();
}

//----------------------------------------------------------------------------------------------------------------
// 共通ヘルパー

// 最後に完走したワークグループだけが false を返し、mip7 以降の生成へ進む。
bool SpdExitWorkgroup<T : ISpdClient>(T c, uint numWorkGroups, uint localInvocationIndex, uint slice)
{
    if (localInvocationIndex == 0)
    {
        c.IncreaseAtomicCounter(slice);
    }
    SpdWorkgroupShuffleBarrier();
    return (c.GetAtomicCounter() != (numWorkGroups - 1));
}

// quad 内 4 レーンの値を集めて縮小する(wave 版のみ使用)。
float4 SpdReduceQuad<T : ISpdClient>(T c, float4 v)
{
    const float4 v0 = v;
    const float4 v1 = QuadReadAcrossX(v);
    const float4 v2 = QuadReadAcrossY(v);
    const float4 v3 = QuadReadAcrossDiagonal(v);
    return c.Reduce4(v0, v1, v2, v3);
}

float4 SpdReduceIntermediate<T : ISpdClient>(T c, uint2 i0, uint2 i1, uint2 i2, uint2 i3)
{
    const float4 v0 = c.LoadIntermediate(i0.x, i0.y);
    const float4 v1 = c.LoadIntermediate(i1.x, i1.y);
    const float4 v2 = c.LoadIntermediate(i2.x, i2.y);
    const float4 v3 = c.LoadIntermediate(i3.x, i3.y);
    return c.Reduce4(v0, v1, v2, v3);
}

// mip6 (LoadMip5 の対象)から 2x2 を読んで縮小する。
float4 SpdReduceLoad4<T : ISpdClient>(T c, uint2 base, uint slice)
{
    const float4 v0 = c.LoadMip5(int2(base + uint2(0, 0)), slice);
    const float4 v1 = c.LoadMip5(int2(base + uint2(0, 1)), slice);
    const float4 v2 = c.LoadMip5(int2(base + uint2(1, 0)), slice);
    const float4 v3 = c.LoadMip5(int2(base + uint2(1, 1)), slice);
    return c.Reduce4(v0, v1, v2, v3);
}

//----------------------------------------------------------------------------------------------------------------
// mip 0-1(ソース 64x64 タイル → 32x32 → 16x16)

void SpdDownsampleMips_0_1Wave<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mips, uint slice)
{
    float4 v[4];

    int2 tex = int2(workGroupID * 64) + int2(x * 2, y * 2);
    int2 pix = int2(workGroupID * 32) + int2(x, y);
    v[0] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[0], 0, slice);

    tex = int2(workGroupID * 64) + int2(x * 2 + 32, y * 2);
    pix = int2(workGroupID * 32) + int2(x + 16, y);
    v[1] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[1], 0, slice);

    tex = int2(workGroupID * 64) + int2(x * 2, y * 2 + 32);
    pix = int2(workGroupID * 32) + int2(x, y + 16);
    v[2] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[2], 0, slice);

    tex = int2(workGroupID * 64) + int2(x * 2 + 32, y * 2 + 32);
    pix = int2(workGroupID * 32) + int2(x + 16, y + 16);
    v[3] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[3], 0, slice);

    if (mips <= 1)
        return;

    v[0] = SpdReduceQuad(c, v[0]);
    v[1] = SpdReduceQuad(c, v[1]);
    v[2] = SpdReduceQuad(c, v[2]);
    v[3] = SpdReduceQuad(c, v[3]);

    if ((localInvocationIndex % 4) == 0)
    {
        c.Store(int2(workGroupID * 16) + int2(x / 2, y / 2), v[0], 1, slice);
        c.StoreIntermediate(x / 2, y / 2, v[0]);

        c.Store(int2(workGroupID * 16) + int2(x / 2 + 8, y / 2), v[1], 1, slice);
        c.StoreIntermediate(x / 2 + 8, y / 2, v[1]);

        c.Store(int2(workGroupID * 16) + int2(x / 2, y / 2 + 8), v[2], 1, slice);
        c.StoreIntermediate(x / 2, y / 2 + 8, v[2]);

        c.Store(int2(workGroupID * 16) + int2(x / 2 + 8, y / 2 + 8), v[3], 1, slice);
        c.StoreIntermediate(x / 2 + 8, y / 2 + 8, v[3]);
    }
}

void SpdDownsampleMips_0_1LDS<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mips, uint slice)
{
    float4 v[4];

    int2 tex = int2(workGroupID * 64) + int2(x * 2, y * 2);
    int2 pix = int2(workGroupID * 32) + int2(x, y);
    v[0] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[0], 0, slice);

    tex = int2(workGroupID * 64) + int2(x * 2 + 32, y * 2);
    pix = int2(workGroupID * 32) + int2(x + 16, y);
    v[1] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[1], 0, slice);

    tex = int2(workGroupID * 64) + int2(x * 2, y * 2 + 32);
    pix = int2(workGroupID * 32) + int2(x, y + 16);
    v[2] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[2], 0, slice);

    tex = int2(workGroupID * 64) + int2(x * 2 + 32, y * 2 + 32);
    pix = int2(workGroupID * 32) + int2(x + 16, y + 16);
    v[3] = c.LoadSource2x2(uint2(tex), slice);
    c.Store(pix, v[3], 0, slice);

    if (mips <= 1)
        return;

    for (uint i = 0; i < 4; i++)
    {
        c.StoreIntermediate(x, y, v[i]);
        SpdWorkgroupShuffleBarrier();
        if (localInvocationIndex < 64)
        {
            v[i] = SpdReduceIntermediate(c,
                uint2(x * 2 + 0, y * 2 + 0), uint2(x * 2 + 1, y * 2 + 0),
                uint2(x * 2 + 0, y * 2 + 1), uint2(x * 2 + 1, y * 2 + 1));
            c.Store(int2(workGroupID * 16) + int2(x + (i % 2) * 8, y + (i / 2) * 8), v[i], 1, slice);
        }
        SpdWorkgroupShuffleBarrier();
    }

    if (localInvocationIndex < 64)
    {
        c.StoreIntermediate(x + 0, y + 0, v[0]);
        c.StoreIntermediate(x + 8, y + 0, v[1]);
        c.StoreIntermediate(x + 0, y + 8, v[2]);
        c.StoreIntermediate(x + 8, y + 8, v[3]);
    }
}

//----------------------------------------------------------------------------------------------------------------
// mip 2-5(タイル内 16x16 → 8x8 → 4x4 → 2x2 → 1x1)。LDS 版のレイアウトコメントは原典のまま。

void SpdDownsampleMip_2Wave<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    float4 v = c.LoadIntermediate(x, y);
    v = SpdReduceQuad(c, v);
    // quad 先頭レーンが結果を書く
    if (localInvocationIndex % 4 == 0)
    {
        c.Store(int2(workGroupID * 8) + int2(x / 2, y / 2), v, mip, slice);
        c.StoreIntermediate(x + (y / 2) % 2, y, v);
    }
}

void SpdDownsampleMip_2LDS<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 64)
    {
        const float4 v = SpdReduceIntermediate(c,
            uint2(x * 2 + 0, y * 2 + 0), uint2(x * 2 + 1, y * 2 + 0),
            uint2(x * 2 + 0, y * 2 + 1), uint2(x * 2 + 1, y * 2 + 1));
        c.Store(int2(workGroupID * 8) + int2(x, y), v, mip, slice);
        // バンクコンフリクトを避ける市松配置で LDS へ格納
        // x 0 x 0 x 0 x 0 x 0 x 0 x 0 x 0
        // 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
        // 0 x 0 x 0 x 0 x 0 x 0 x 0 x 0 x
        // ...
        c.StoreIntermediate(x * 2 + y % 2, y * 2, v);
    }
}

void SpdDownsampleMip_3Wave<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 64)
    {
        float4 v = c.LoadIntermediate(x * 2 + y % 2, y * 2);
        v = SpdReduceQuad(c, v);
        if (localInvocationIndex % 4 == 0)
        {
            c.Store(int2(workGroupID * 4) + int2(x / 2, y / 2), v, mip, slice);
            c.StoreIntermediate(x * 2 + y / 2, y * 2, v);
        }
    }
}

void SpdDownsampleMip_3LDS<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 16)
    {
        // x 0 x 0
        // 0 0 0 0
        // 0 x 0 x
        // 0 0 0 0
        const float4 v = SpdReduceIntermediate(c,
            uint2(x * 4 + 0 + 0, y * 4 + 0), uint2(x * 4 + 2 + 0, y * 4 + 0),
            uint2(x * 4 + 0 + 1, y * 4 + 2), uint2(x * 4 + 2 + 1, y * 4 + 2));
        c.Store(int2(workGroupID * 4) + int2(x, y), v, mip, slice);
        // x 0 0 0 x 0 0 0 x 0 0 0 x 0 0 0
        // 0 ...
        // 0 x 0 0 0 x 0 0 0 x 0 0 0 x 0 0
        // ...
        c.StoreIntermediate(x * 4 + y, y * 4, v);
    }
}

void SpdDownsampleMip_4Wave<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 16)
    {
        float4 v = c.LoadIntermediate(x * 4 + y, y * 4);
        v = SpdReduceQuad(c, v);
        if (localInvocationIndex % 4 == 0)
        {
            c.Store(int2(workGroupID * 2) + int2(x / 2, y / 2), v, mip, slice);
            c.StoreIntermediate(x / 2 + y, 0, v);
        }
    }
}

void SpdDownsampleMip_4LDS<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 4)
    {
        // x 0 0 0 x 0 0 0
        // ...
        // 0 x 0 0 0 x 0 0
        const float4 v = SpdReduceIntermediate(c,
            uint2(x * 8 + 0 + 0 + y * 2, y * 8 + 0),
            uint2(x * 8 + 4 + 0 + y * 2, y * 8 + 0),
            uint2(x * 8 + 0 + 1 + y * 2, y * 8 + 4),
            uint2(x * 8 + 4 + 1 + y * 2, y * 8 + 4));
        c.Store(int2(workGroupID * 2) + int2(x, y), v, mip, slice);
        // x x x x 0 ...
        // 0 ...
        c.StoreIntermediate(x + y * 2, 0, v);
    }
}

void SpdDownsampleMip_5Wave<T : ISpdClient>(T c, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 4)
    {
        float4 v = c.LoadIntermediate(localInvocationIndex, 0);
        v = SpdReduceQuad(c, v);
        if (localInvocationIndex % 4 == 0)
        {
            c.Store(int2(workGroupID), v, mip, slice);
        }
    }
}

void SpdDownsampleMip_5LDS<T : ISpdClient>(T c, uint2 workGroupID, uint localInvocationIndex, uint mip, uint slice)
{
    if (localInvocationIndex < 1)
    {
        // x x x x 0 ...
        // 0 ...
        const float4 v = SpdReduceIntermediate(c, uint2(0, 0), uint2(1, 0), uint2(2, 0), uint2(3, 0));
        c.Store(int2(workGroupID), v, mip, slice);
    }
}

void SpdDownsampleNextFourWave<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint baseMip, uint mips, uint slice)
{
    if (mips <= baseMip)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_2Wave(c, x, y, workGroupID, localInvocationIndex, baseMip, slice);

    if (mips <= baseMip + 1)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_3Wave(c, x, y, workGroupID, localInvocationIndex, baseMip + 1, slice);

    if (mips <= baseMip + 2)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_4Wave(c, x, y, workGroupID, localInvocationIndex, baseMip + 2, slice);

    if (mips <= baseMip + 3)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_5Wave(c, workGroupID, localInvocationIndex, baseMip + 3, slice);
}

void SpdDownsampleNextFourLDS<T : ISpdClient>(T c, uint x, uint y, uint2 workGroupID, uint localInvocationIndex, uint baseMip, uint mips, uint slice)
{
    if (mips <= baseMip)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_2LDS(c, x, y, workGroupID, localInvocationIndex, baseMip, slice);

    if (mips <= baseMip + 1)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_3LDS(c, x, y, workGroupID, localInvocationIndex, baseMip + 1, slice);

    if (mips <= baseMip + 2)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_4LDS(c, x, y, workGroupID, localInvocationIndex, baseMip + 2, slice);

    if (mips <= baseMip + 3)
        return;
    SpdWorkgroupShuffleBarrier();
    SpdDownsampleMip_5LDS(c, workGroupID, localInvocationIndex, baseMip + 3, slice);
}

//----------------------------------------------------------------------------------------------------------------
// mip 6-7(最終ワークグループのみ。mip6 の 64x64 相当を 1 ワークグループで処理する)

void SpdDownsampleMips_6_7<T : ISpdClient>(T c, uint x, uint y, uint mips, uint slice)
{
    int2 tex = int2(x * 4 + 0, y * 4 + 0);
    int2 pix = int2(x * 2 + 0, y * 2 + 0);
    const float4 v0 = SpdReduceLoad4(c, uint2(tex), slice);
    c.Store(pix, v0, 6, slice);

    tex = int2(x * 4 + 2, y * 4 + 0);
    pix = int2(x * 2 + 1, y * 2 + 0);
    const float4 v1 = SpdReduceLoad4(c, uint2(tex), slice);
    c.Store(pix, v1, 6, slice);

    tex = int2(x * 4 + 0, y * 4 + 2);
    pix = int2(x * 2 + 0, y * 2 + 1);
    const float4 v2 = SpdReduceLoad4(c, uint2(tex), slice);
    c.Store(pix, v2, 6, slice);

    tex = int2(x * 4 + 2, y * 4 + 2);
    pix = int2(x * 2 + 1, y * 2 + 1);
    const float4 v3 = SpdReduceLoad4(c, uint2(tex), slice);
    c.Store(pix, v3, 6, slice);

    if (mips <= 7)
        return;
    // 同一スレッド内の値だけを使うのでバリア不要

    const float4 v = c.Reduce4(v0, v1, v2, v3);
    c.Store(int2(x, y), v, 7, slice);
    c.StoreIntermediate(x, y, v);
}

//----------------------------------------------------------------------------------------------------------------
// 公開 API

/// 64x64 タイルを 1 ワークグループ(256 スレッド)でダウンサンプルし、最後に完走したワークグループが
/// 残りのミップ(7..12)まで生成する。wave(quad)演算を使う標準版。
///
/// @param c                     リソースアクセスの実装(ISpdClient)
/// @param workGroupID           ワークグループ ID(部分矩形更新時は workGroupOffset を加算済みであること)
/// @param localInvocationIndex  グループ内 1D スレッド番号(SV_GroupIndex)
/// @param mips                  生成するミップ数(1..12)
/// @param numWorkGroups         スライスあたりのディスパッチ総ワークグループ数
/// @param slice                 入力テクスチャのスライス
public void SpdDownsample<T : ISpdClient>(T c, uint2 workGroupID, uint localInvocationIndex, uint mips, uint numWorkGroups, uint slice)
{
    // mip 0-1
    const uint2 subXY = SpdRemapForWaveReduction(localInvocationIndex % 64);
    const uint x = subXY.x + 8 * ((localInvocationIndex >> 6) % 2);
    const uint y = subXY.y + 8 * (localInvocationIndex >> 7);
    SpdDownsampleMips_0_1Wave(c, x, y, workGroupID, localInvocationIndex, mips, slice);

    // mip 2-5
    SpdDownsampleNextFourWave(c, x, y, workGroupID, localInvocationIndex, 2, mips, slice);

    if (mips <= 6)
        return;

    // グローバルアトミックカウンタを進め、最後のワークグループ以外はここで終了
    if (SpdExitWorkgroup(c, numWorkGroups, localInvocationIndex, slice))
        return;

    // 次回ディスパッチに備えてカウンタを 0 へ戻す
    c.ResetAtomicCounter(slice);

    // mip 6-7(以降は残った 1 ワークグループが最大 64x64 テクセルを処理)
    SpdDownsampleMips_6_7(c, x, y, mips, slice);

    // mip 8-11
    SpdDownsampleNextFourWave(c, x, y, uint2(0, 0), localInvocationIndex, 8, mips, slice);
}

/// SpdDownsample の LDS フォールバック版(FFX_SPD_NO_WAVE_OPERATIONS 相当)。
/// quad 演算が使えないターゲット向け。セマンティクスは SpdDownsample と同一。
public void SpdDownsampleNoWave<T : ISpdClient>(T c, uint2 workGroupID, uint localInvocationIndex, uint mips, uint numWorkGroups, uint slice)
{
    const uint2 subXY = SpdRemapForWaveReduction(localInvocationIndex % 64);
    const uint x = subXY.x + 8 * ((localInvocationIndex >> 6) % 2);
    const uint y = subXY.y + 8 * (localInvocationIndex >> 7);
    SpdDownsampleMips_0_1LDS(c, x, y, workGroupID, localInvocationIndex, mips, slice);

    SpdDownsampleNextFourLDS(c, x, y, workGroupID, localInvocationIndex, 2, mips, slice);

    if (mips <= 6)
        return;

    if (SpdExitWorkgroup(c, numWorkGroups, localInvocationIndex, slice))
        return;

    c.ResetAtomicCounter(slice);

    SpdDownsampleMips_6_7(c, x, y, mips, slice);

    SpdDownsampleNextFourLDS(c, x, y, uint2(0, 0), localInvocationIndex, 8, mips, slice);
}
