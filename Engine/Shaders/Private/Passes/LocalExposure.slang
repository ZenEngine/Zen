// ローカル露出のグリッド生成(設計: Docs/Design/LocalExposureImplementationPlan.md D3)。
//   CsLocalExposureClear  : 集計バッファを 0 にする(グラフの一時バッファは初期値が保証されない。毎フレーム集計の前に必ず通す)。
//   CsLocalExposureSplat  : 画素のピボット相対 log 輝度を、画面タイル × 輝度ビンへ整数の固定小数点で集計する。
//                           16×16 のグループ(= タイルの 1/4)が groupshared の整数へ InterlockedAdd し、最後にバッファへ InterlockedAdd する。
//                           整数の加算は順序に依らないので、結果はビット一致で決定的。
//   CsLocalExposureFilter : 1 軸ぶんの平滑化(axis = 0:X / 1:Y / 2:輝度)。和と重みを別々に平滑化する(割るのは読む側)。
//                           セルは [1,4,6,4,1]/16、広域 base 用のタイルは 9 タップの二項カーネル [1,8,28,56,70,56,28,8,1]/256(X と Y だけ)。
//                           端はタップの座標を端へ寄せる(端の値を繰り返す)。
// バッファの形式は ZnShaders.PostProcess.LocalExposure の冒頭を参照。

import ZnShaders.Core.Color;                 // Luminance(Rec.709 測光輝度)
import ZnShaders.PostProcess.ExposureState;  // ResolveExposure(表示露出の共有規則)
import ZnShaders.PostProcess.LocalExposure;

// パス定数(b2)。全エントリ共有。C++ は生成ミラーを充填する。
struct LocalExposurePassConstants
{
    uint sceneColorIndex;     // HDR シーンカラーの SRV(Splat)
    uint exposureBufferIndex; // 自動露出の状態バッファの SRV。0xFFFFFFFF = マニュアル(Splat)
    float manualExposure;     // 状態バッファが無効 / 未初期化のときの表示露出(Splat)
    float middleGray;         // 全体露出の基準(ExposureParams::middleGray)

    float compensationEV;     // 全体露出の補正 EV(ピボットから除く)
    uint width;               // シーンカラーの寸法
    uint height;
    uint gridWidth;           // タイル数 = ceil(寸法 / 32)

    uint gridHeight;
    uint accumUavIndex;       // 集計バッファ(uint)の UAV(Clear / Splat)
    uint sourceSrvIndex;      // 平滑化の入力(Filter)
    uint destUavIndex;        // 平滑化の出力(float。Filter)

    uint axis;                // 平滑化する軸(0 = X / 1 = Y / 2 = 輝度)
    uint sourceIsInteger;     // 1 = 入力は集計バッファ(uint)。0 = float
    uint pad0;
    uint pad1;
};
ConstantBuffer<LocalExposurePassConstants> gLocalExposure : register(b2);

uint2 GridSize()
{
    return uint2(gLocalExposure.gridWidth, gLocalExposure.gridHeight);
}

// ===== 集計バッファのクリア =====

// 1 スレッド = 1 タイル(そのタイルの全セルと広域 base 用エントリを 0 にする)。ディスパッチはタイル数の 2 次元
// (全語を 1 次元に並べると、大きな画像でグループ数が 1 軸の上限 65535 を超える)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsLocalExposureClear(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 gridSize = GridSize();
    if (dispatchThreadId.x >= gridSize.x || dispatchThreadId.y >= gridSize.y)
    {
        return;
    }
    RWByteAddressBuffer accum = (DescriptorHandle<RWByteAddressBuffer>)gLocalExposure.accumUavIndex;
    for (uint bin = 0; bin < kLocalExposureBins; ++bin)
    {
        accum.Store2(LocalExposureCellOffset(dispatchThreadId.xy, bin, gridSize), uint2(0u, 0u));
    }
    accum.Store2(LocalExposureTileOffset(dispatchThreadId.xy, gridSize), uint2(0u, 0u));
}

// ===== 集計 =====

// [0 .. 2×ビン数) = セルの { Σ 重み × 値, Σ 重み }、その後ろ 2 語 = タイルの { Σ 値, 画素数 }。
static const uint kGroupWords = kLocalExposureBins * 2 + 2;
groupshared uint gsAccum[kGroupWords];

[numthreads(16, 16, 1)]
[shader("compute")]
void CsLocalExposureSplat(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < kGroupWords)
    {
        gsAccum[groupIndex] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    if (dispatchThreadId.x < gLocalExposure.width && dispatchThreadId.y < gLocalExposure.height)
    {
        Texture2D<float4> sceneColor = (DescriptorHandle<Texture2D<float4>>)gLocalExposure.sceneColorIndex;
        const float luminance = Luminance(sceneColor.Load(int3(dispatchThreadId.xy, 0)).rgb);
        if (LocalExposureIsMeasurable(luminance))
        {
            const float exposure = ResolveExposure(gLocalExposure.exposureBufferIndex, gLocalExposure.manualExposure);
            const float pivot = LocalExposurePivot(gLocalExposure.middleGray, exposure, gLocalExposure.compensationEV);
            const uint value = LocalExposureEncodeValue(LocalExposureRelativeLogLuminance(luminance, pivot));

            // 隣接 2 ビンへ線形に分ける(整数。q0 + q1 = 64)。上端の値は下側のビンを 31 に寄せて q1 = 64(上端のビンへ二重に入れない)。
            const uint lowerBin = min(value / kLocalExposureValueScale, kLocalExposureBins - 2);
            const uint fraction = value - lowerBin * kLocalExposureValueScale; // 0 〜 256
            const uint upperWeight = (fraction * kLocalExposureWeightScale + kLocalExposureValueScale / 2) / kLocalExposureValueScale;
            const uint lowerWeight = kLocalExposureWeightScale - upperWeight;
            if (lowerWeight != 0)
            {
                InterlockedAdd(gsAccum[lowerBin * 2 + 0], lowerWeight * value);
                InterlockedAdd(gsAccum[lowerBin * 2 + 1], lowerWeight);
            }
            if (upperWeight != 0)
            {
                InterlockedAdd(gsAccum[(lowerBin + 1) * 2 + 0], upperWeight * value);
                InterlockedAdd(gsAccum[(lowerBin + 1) * 2 + 1], upperWeight);
            }
            InterlockedAdd(gsAccum[kLocalExposureBins * 2 + 0], value);
            InterlockedAdd(gsAccum[kLocalExposureBins * 2 + 1], 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex < kGroupWords && gsAccum[groupIndex] != 0)
    {
        // グループは 16×16 画素 = タイル(32×32)の 1/4。4 グループが同じタイルへ足すのでバッファ側も InterlockedAdd。
        const uint2 tile = groupId.xy / (kLocalExposureTilePixels / 16);
        const uint2 gridSize = GridSize();
        const uint offset = groupIndex < kLocalExposureBins * 2
            ? LocalExposureCellOffset(tile, groupIndex / 2, gridSize) + (groupIndex & 1u) * 4
            : LocalExposureTileOffset(tile, gridSize) + (groupIndex - kLocalExposureBins * 2) * 4;
        RWByteAddressBuffer accum = (DescriptorHandle<RWByteAddressBuffer>)gLocalExposure.accumUavIndex;
        uint original;
        accum.InterlockedAdd(offset, gsAccum[groupIndex], original);
    }
}

// ===== 平滑化(1 軸) =====

float2 LoadEntry(ByteAddressBuffer source, uint offset)
{
    const uint2 raw = source.Load2(offset);
    return gLocalExposure.sourceIsInteger != 0 ? float2(raw) : asfloat(raw);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsLocalExposureFilter(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 gridSize = GridSize();
    if (dispatchThreadId.x >= gridSize.x || dispatchThreadId.y >= gridSize.y)
    {
        return;
    }
    const int2 tile = int2(dispatchThreadId.xy);
    const int2 lastTile = int2(gridSize) - 1;
    ByteAddressBuffer source = (DescriptorHandle<ByteAddressBuffer>)gLocalExposure.sourceSrvIndex;
    RWByteAddressBuffer dest = (DescriptorHandle<RWByteAddressBuffer>)gLocalExposure.destUavIndex;
    const uint axis = gLocalExposure.axis;

    // ---- セル: [1, 4, 6, 4, 1] / 16。 ----
    static const float kCellKernel[5] = { 1.0 / 16.0, 4.0 / 16.0, 6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0 };
    for (uint bin = 0; bin < kLocalExposureBins; ++bin)
    {
        float2 sum = float2(0.0, 0.0);
        for (int tap = -2; tap <= 2; ++tap)
        {
            int2 sampleTile = tile;
            int sampleBin = int(bin);
            if (axis == 0) { sampleTile.x = clamp(tile.x + tap, 0, lastTile.x); }
            else if (axis == 1) { sampleTile.y = clamp(tile.y + tap, 0, lastTile.y); }
            else { sampleBin = clamp(int(bin) + tap, 0, int(kLocalExposureBins) - 1); }
            sum += LoadEntry(source, LocalExposureCellOffset(uint2(sampleTile), uint(sampleBin), gridSize)) * kCellKernel[tap + 2];
        }
        dest.Store2(LocalExposureCellOffset(uint2(tile), bin, gridSize), asuint(sum));
    }

    // ---- 広域 base 用のタイル: 9 タップの二項カーネル(X と Y)。輝度軸の回はそのまま写す。
    //      端は 9 タップの座標を 1 回だけ端へ寄せる(「5 タップを端で寄せながら 2 回」とは端の数タイルで値が異なる。仕様はこちら)。 ----
    static const float kTileKernel[9] = { 1.0 / 256.0, 8.0 / 256.0, 28.0 / 256.0, 56.0 / 256.0, 70.0 / 256.0,
        56.0 / 256.0, 28.0 / 256.0, 8.0 / 256.0, 1.0 / 256.0 };
    float2 tileSum = float2(0.0, 0.0);
    if (axis >= 2)
    {
        tileSum = LoadEntry(source, LocalExposureTileOffset(uint2(tile), gridSize));
    }
    else
    {
        for (int tap = -4; tap <= 4; ++tap)
        {
            int2 sampleTile = tile;
            if (axis == 0) { sampleTile.x = clamp(tile.x + tap, 0, lastTile.x); }
            else { sampleTile.y = clamp(tile.y + tap, 0, lastTile.y); }
            tileSum += LoadEntry(source, LocalExposureTileOffset(uint2(sampleTile), gridSize)) * kTileKernel[tap + 4];
        }
    }
    dest.Store2(LocalExposureTileOffset(uint2(tile), gridSize), asuint(tileSum));
}
