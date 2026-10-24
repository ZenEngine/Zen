// 自動露出(ヒストグラム方式 + EV100)。
//   CsAutoExposureHistogram: HDR シーンカラーの log2 輝度を 64 ビンへ集計する(タイルごとに groupshared 集計)。
//   CsAutoExposureReduce   : パーセンタイル刈り込み → 平均 log 輝度 → 目標 EV100 → 時間適応 → 露出を書き出す。
// 定式化:
//   EV100 = log2(avgLum * 100 / 12.5)          (ISO100・反射光メータ定数 K = 12.5)
//   exposure = middleGray / (0.125 * 2^EV100)  (EV100 が指す輝度を middleGray へ写す)
// 露出の基準は **middleGray を明示して決める**。写真式の exposure = 1/(1.2·2^EV100) は
// 測光輝度を 0.104 へ写す = ミドルグレー 0.18 基準より約 0.79 EV 暗い(2026-09 修正)。
// 露出は 12B の raw バッファ({ exposure, ev100, magic })に常駐し、Tonemap がフレーム内バリア越しに読む。

import ZnShaders.Core.Color; // Luminance(Rec.709 測光輝度)
import ZnShaders.PostProcess.ExposureState; // 状態バッファのレイアウト/kAutoExposureMagic(読み手と共有)

static const uint kHistogramBins = 64;

// パス定数(b2)。ヒストグラム/縮約の両エントリで共有する(1 ファイル 1 つの b2 が規約。Ssao.slang と同様)。
struct AutoExposurePassConstants
{
    uint sceneColorIndex;           // HDR シーンカラー(RGBA16F)の SRV(ヒストグラムのみ)
    uint histogramUavIndex;         // ヒストグラム(uint × 64、raw)の UAV
    uint exposureUavIndex;          // 露出状態({ exposure, ev100, magic })の UAV(縮約のみ)
    uint width;                     // シーンカラーの寸法
    uint height;
    float minLogLuminance;          // ビン 1 に対応する log2 輝度(これ未満はビン 0 = 黒として計測対象外)
    float inverseLogLuminanceRange; // 1 / logLuminanceRange
    float logLuminanceRange;
    float deltaTime;                // 秒
    float speedUp;                  // 明所への適応速度(目は明順応の方が速い)
    float speedDown;                // 暗所への適応速度
    float exposureCompensation;     // 露出補正(EV。+で明るく写す)
    float lowPercentile;            // この割合より暗い画素を計測から捨てる(0..1)
    float highPercentile;           // この割合より明るい画素を捨てる(太陽ディスク等の外れ値)
    float minEv100;                 // 適応範囲のクランプ
    float maxEv100;
    float middleGray;               // 測光輝度を写す先(トーンマップ前・線形)。0.18 = ミドルグレー
    uint resetAdaptation;           // 1 = 適応をやり直す(初回 / カメラカット)。CPU が 1 フレームだけ立てる
};
ConstantBuffer<AutoExposurePassConstants> gAutoExposureConstants : register(b2);

// ===== パス 1: ヒストグラム集計 =====

groupshared uint gsHistogram[kHistogramBins];

[numthreads(16, 16, 1)]
[shader("compute")]
void CsAutoExposureHistogram(uint3 dispatchThreadId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < kHistogramBins)
    {
        gsHistogram[groupIndex] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    if (dispatchThreadId.x < gAutoExposureConstants.width
        && dispatchThreadId.y < gAutoExposureConstants.height)
    {
        DescriptorHandle<Texture2D<float4>> sceneHandle =
            (DescriptorHandle<Texture2D<float4>>)gAutoExposureConstants.sceneColorIndex;
        Texture2D<float4> sceneColor = sceneHandle;
        const float3 color = sceneColor.Load(int3(dispatchThreadId.xy, 0)).rgb;
        const float luminance = Luminance(color);

        // ビン 0 = 完全な黒(未照明。計測から除外)。ビン 1..63 = [minLogLum, minLogLum + range] を
        // 線形分割し、レンジ下端より暗い画素は saturate で下端へクランプして**計測に含める**。
        // 「どこから計測するか」の真実は minLogLuminance ただ 1 つ — ここに固定閾値を持たない
        // (旧実装の 1e-6 は計測空間の値で、物理 0.067 cd/m² 相当 = 設定レンジの下 10 EV を無効化していた)。
        uint bin = 0;
        if (luminance > 0.0)
        {
            const float t = saturate((log2(luminance) - gAutoExposureConstants.minLogLuminance)
                * gAutoExposureConstants.inverseLogLuminanceRange);
            // 1..63 を 63 等分。t == 1(レンジ上端以上)は 63 に入り、その復元中心 62.5/63 は
            // レンジ内に収まる。旧 (uint)(t*62+1) は t == 1 だけの退化ビン 63 を作り、
            // 復元値が上端 + range/124 = 0.258 EV(露出で 16.4%)外側へ出ていた。
            bin = min((uint)(t * 63.0) + 1, kHistogramBins - 1);
        }
        InterlockedAdd(gsHistogram[bin], 1);
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex < kHistogramBins && gsHistogram[groupIndex] > 0)
    {
        DescriptorHandle<RWByteAddressBuffer> histogramHandle =
            (DescriptorHandle<RWByteAddressBuffer>)gAutoExposureConstants.histogramUavIndex;
        RWByteAddressBuffer histogram = histogramHandle;
        uint original;
        histogram.InterlockedAdd(groupIndex * 4, gsHistogram[groupIndex], original);
    }
}

// ===== パス 2: 縮約 + 時間適応 =====

groupshared uint gsCounts[kHistogramBins];

[numthreads(kHistogramBins, 1, 1)]
[shader("compute")]
void CsAutoExposureReduce(uint groupIndex : SV_GroupIndex)
{
    DescriptorHandle<RWByteAddressBuffer> histogramHandle =
        (DescriptorHandle<RWByteAddressBuffer>)gAutoExposureConstants.histogramUavIndex;
    RWByteAddressBuffer histogram = histogramHandle;

    // 全ビンを共有メモリへ取り込み、同時にゼロクリア(次フレームの集計に備える)。
    gsCounts[groupIndex] = histogram.Load(groupIndex * 4);
    histogram.Store(groupIndex * 4, 0);
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex != 0)
    {
        return;
    }

    DescriptorHandle<RWByteAddressBuffer> exposureHandle =
        (DescriptorHandle<RWByteAddressBuffer>)gAutoExposureConstants.exposureUavIndex;
    RWByteAddressBuffer exposureState = exposureHandle;

    // リセット要求は**総数を数える前に**反映する。以降の早期 return(全黒/計測画素なし)を
    // 通っても、前シーンの露出が magic ごと生き残らないようにするため。
    // magic を落とす = 読み手(ResolveExposure)はマニュアル露出へ落ち、次に確定するまでそのまま。
    if (gAutoExposureConstants.resetAdaptation != 0)
    {
        exposureState.Store(kAutoExposureStateMagicOffset, 0);
    }

    // ---- パーセンタイル刈り込み付きの平均 log 輝度(ビン 0 = 黒は総数から除外)。 ----
    float total = 0.0;
    for (uint i = 1; i < kHistogramBins; ++i)
    {
        total += (float)gsCounts[i];
    }
    if (total <= 0.0)
    {
        return; // 全黒(シーン未描画等)。前フレームの露出を保持する
    }

    const float lowClip = total * gAutoExposureConstants.lowPercentile;
    const float highClip = total * gAutoExposureConstants.highPercentile;
    float running = 0.0;
    float weightedSum = 0.0;
    float weightTotal = 0.0;
    for (uint bin = 1; bin < kHistogramBins; ++bin)
    {
        const float count = (float)gsCounts[bin];
        const float binStart = running;
        running += count;
        // このビンのうち [lowClip, highClip] 区間に入っている画素数だけを採用する。
        const float usable = max(0.0, min(running, highClip) - max(binStart, lowClip));
        const float binLogLum = gAutoExposureConstants.minLogLuminance
            + (((float)(bin - 1) + 0.5) / 63.0) * gAutoExposureConstants.logLuminanceRange;
        weightedSum += usable * binLogLum;
        weightTotal += usable;
    }
    if (weightTotal <= 0.0)
    {
        return;
    }

    const float averageLuminance = exp2(weightedSum / weightTotal);

    // ---- EV100 化 + クランプ。適応するのは**シーンの** EV で、露出補正は含めない
    //      (補正をクランプの内側に入れると、上下限に張り付いたときだけ効かなくなる)。 ----
    const float targetEv100 = clamp(log2(averageLuminance * 100.0 / 12.5),
        gAutoExposureConstants.minEv100, gAutoExposureConstants.maxEv100);

    // ---- 時間適応(指数追従)。初回/リセット(マーカー不一致)は目標値へスナップする。 ----
    float ev100 = targetEv100;
    if (exposureState.Load(kAutoExposureStateMagicOffset) == kAutoExposureMagic)
    {
        const float previous = asfloat(exposureState.Load(kAutoExposureStateEv100Offset));
        const float speed = targetEv100 > previous
            ? gAutoExposureConstants.speedUp    // EV 上昇 = 明所への適応(速い)
            : gAutoExposureConstants.speedDown; // EV 下降 = 暗所への適応(遅い)
        ev100 = previous + (targetEv100 - previous)
            * (1.0 - exp(-gAutoExposureConstants.deltaTime * speed));
    }

    // EV100 → その EV が指す輝度(L = 12.5 · 2^EV100 / 100)→ それを middleGray へ写す倍率。
    // 露出補正は適応 EV とは別に最終倍率へ掛ける = クランプ位置に関係なく「+1 EV で必ず 2 倍」。
    const float meteredLuminance = 0.125 * exp2(ev100);
    const float exposure = (gAutoExposureConstants.middleGray / meteredLuminance)
        * exp2(gAutoExposureConstants.exposureCompensation);
    exposureState.Store(kAutoExposureStateExposureOffset, asuint(exposure));
    exposureState.Store(kAutoExposureStateEv100Offset, asuint(ev100)); // 補正を含まない適応後シーン EV
    exposureState.Store(kAutoExposureStateMagicOffset, kAutoExposureMagic);
}
