// ローカル露出の共有定義(式・グリッドの形式)。集計 / 平滑化の CS(Passes/LocalExposure.slang)と、適用側が同じものを import する。
// C++ の対 = ZnRenderer/PostProcess/LocalExposureMath.h(同じ式・同じ定数。テストの基準)。
// 設計: Docs/Design/LocalExposureImplementationPlan.md D1〜D3。
//
// 量はすべて「ピボット相対の log2 輝度」(EV)で扱う: r = log2(Y) - p。
// グリッド = 画面タイル(内部解像度の 32×32 画素)× 輝度軸 33 ビン(-16〜+16 EV・1 EV 刻み)。
// バッファ(raw)の形式は集計(uint)と平滑化後(float)で共通:
//   セル (x, y, z)   : +0 = Σ 重み × 値、+4 = Σ 重み      (位置 = LocalExposureCellOffset)
//   タイル (x, y)    : +0 = Σ 値、     +4 = 画素数        (位置 = LocalExposureTileOffset。広域 base 用。セル群の後ろ)
// 値 v = round((r + 16) × 256)、隣接 2 ビンの重み q0 + q1 = 64(整数)。復号は Σ(重み×値) / (256 × Σ重み) - 16。
module "ZnShaders.PostProcess.LocalExposure";

public static const float kLocalExposureRangeEv = 16.0;
public static const uint kLocalExposureBins = 33;
public static const uint kLocalExposureTilePixels = 32;
public static const uint kLocalExposureValueScale = 256;
public static const uint kLocalExposureWeightScale = 64;
public static const uint kLocalExposureEntryBytes = 8;

/** ピボット = いまの全体露出が「中間」とみなすシーン輝度の log2(露出補正を除く)。exposure は表示に掛ける線形倍率(補正込み)。 */
public float LocalExposurePivot(float middleGray, float exposure, float compensationEV)
{
    return log2(middleGray) - log2(exposure) + compensationEV;
}

/** 統計に入れる画素か(正で有限)。黒と非有限は入れない。値の比較ではなくビットで判定する。 */
public bool LocalExposureIsMeasurable(float luminance)
{
    return luminance > 0.0 && (asuint(luminance) & 0x7F800000u) != 0x7F800000u;
}

/** 画素のピボット相対 log 輝度(範囲へ寄せる)。luminance は LocalExposureIsMeasurable であること。 */
public float LocalExposureRelativeLogLuminance(float luminance, float pivot)
{
    return clamp(log2(luminance) - pivot, -kLocalExposureRangeEv, kLocalExposureRangeEv);
}

/** 相対 log 輝度 → 固定小数点の値(0 〜 2 × 16 × 256)。 */
public uint LocalExposureEncodeValue(float relativeLogLuminance)
{
    return (uint)((relativeLogLuminance + kLocalExposureRangeEv) * float(kLocalExposureValueScale) + 0.5);
}

/** smoothstep(-w, w, x) の x についての積分(I(0) = 0)。w = 1 EV。x <= -w で定数、x >= w で傾き 1。 */
public float LocalExposureSlopeIntegral(float x)
{
    const float w = 1.0;
    if (x <= -w)
    {
        return -3.0 * w / 16.0;
    }
    if (x >= w)
    {
        return x - 3.0 * w / 16.0;
    }
    const float t = (x + w) / (2.0 * w);
    return w * (2.0 * t * t * t - t * t * t * t - 3.0 / 16.0);
}

/** base の写像 F。F(0) = 0、F'(b) = lerp(s, h, smoothstep(-w, w, b))。 */
public float LocalExposureBaseCurve(float base, float shadowContrast, float highlightContrast)
{
    return shadowContrast * base + (highlightContrast - shadowContrast) * LocalExposureSlopeIntegral(base);
}

/** 適用側のパラメータ(定数バッファへそのまま入れる。64B)。gridSrv = 0xFFFFFFFF は「ローカル露出なし」。 */
public struct LocalExposureApplyParams
{
    public uint gridSrv;            // 平滑化後のグリッド(raw・float)の SRV
    public uint gridWidth;          // タイル数
    public uint gridHeight;
    public float strength;

    public float shadowContrast;
    public float highlightContrast;
    public float maxBrightenEV;
    public float maxDarkenEV;

    public float softMix;
    public float tilesPerUvX;       // グリッドを作った画像の幅 / 32(uv → タイル座標の倍率。端のタイルは画面からはみ出す)
    public float tilesPerUvY;
    public float middleGray;        // ピボット用(ExposureParams::middleGray)

    public float compensationEV;    // ピボット用(ExposureParams::compensationEV)
    public uint debugMode;          // 0 = 通常 / 1 = 補正量 / 2 = base / 3 = detail(表示は呼び出し側)
    public uint pad0;
    public uint pad1;
};

/** 1 画素の評価結果(デバッグ表示が途中の値を使う)。valid = false は「補正しない」(deltaEV = 0)。 */
public struct LocalExposureEvaluation
{
    public float deltaEV;
    public float base;      // ピボット相対の base
    public float relative;  // ピボット相対の画素の log 輝度
    public bool clamped;    // 上限で頭打ちになった
    public bool valid;
};

/**
* グリッドを画素の位置と log 輝度で読み(3 軸の線形補間。端はセルの中心へ寄せる)、base を返す。
* 統計の無い場所は使わない: 輪郭を保つ base(セル)が空なら広域 base(タイル)、それも空なら hasBase = false。
*/
public float LocalExposureSampleBase(LocalExposureApplyParams params, float2 uv, float relativeLogLuminance, out bool hasBase)
{
    ByteAddressBuffer grid = (DescriptorHandle<ByteAddressBuffer>)params.gridSrv;
    const uint2 gridSize = uint2(params.gridWidth, params.gridHeight);
    const int2 lastTile = int2(gridSize) - 1;

    const float2 tileCoord = uv * float2(params.tilesPerUvX, params.tilesPerUvY) - 0.5;
    const float2 tileFloor = floor(tileCoord);
    const float2 tileFraction = tileCoord - tileFloor;
    const int2 tile0 = clamp(int2(tileFloor), int2(0, 0), lastTile);
    const int2 tile1 = clamp(int2(tileFloor) + 1, int2(0, 0), lastTile);

    const float binCoord = relativeLogLuminance + kLocalExposureRangeEv; // 0 〜 32
    const float binFloor = min(floor(binCoord), float(kLocalExposureBins - 2));
    const float binFraction = binCoord - binFloor;
    const uint bin0 = uint(binFloor);

    float2 edge = float2(0.0, 0.0); // { Σ 重み × 値, Σ 重み }
    float2 soft = float2(0.0, 0.0); // { Σ 値, 画素数 }
    for (uint corner = 0; corner < 4; ++corner)
    {
        const uint2 tile = uint2((corner & 1u) != 0 ? tile1.x : tile0.x, (corner & 2u) != 0 ? tile1.y : tile0.y);
        const float weight = ((corner & 1u) != 0 ? tileFraction.x : 1.0 - tileFraction.x)
            * ((corner & 2u) != 0 ? tileFraction.y : 1.0 - tileFraction.y);
        const float2 lower = asfloat(grid.Load2(LocalExposureCellOffset(tile, bin0, gridSize)));
        const float2 upper = asfloat(grid.Load2(LocalExposureCellOffset(tile, bin0 + 1, gridSize)));
        edge += lerp(lower, upper, binFraction) * weight;
        soft += asfloat(grid.Load2(LocalExposureTileOffset(tile, gridSize))) * weight;
    }

    const float kMinWeight = 1.0e-6;
    const bool hasEdge = edge.y > kMinWeight;
    const bool hasSoft = soft.y > kMinWeight;
    hasBase = hasEdge || hasSoft;
    if (!hasBase)
    {
        return 0.0;
    }
    const float scale = float(kLocalExposureValueScale);
    const float edgeBase = hasEdge ? edge.x / (scale * edge.y) - kLocalExposureRangeEv : 0.0;
    const float softBase = hasSoft ? soft.x / (scale * soft.y) - kLocalExposureRangeEv : 0.0;
    if (!hasEdge)
    {
        return softBase;
    }
    if (!hasSoft)
    {
        return edgeBase;
    }
    return lerp(edgeBase, softBase, params.softMix);
}

/** 1 画素を評価する。exposure = 表示に掛ける全体露出(補正込み)。luminance = 局所補正前の画素の輝度。 */
public LocalExposureEvaluation LocalExposureEvaluate(LocalExposureApplyParams params, float2 uv, float luminance, float exposure)
{
    LocalExposureEvaluation result;
    result.deltaEV = 0.0;
    result.base = 0.0;
    result.relative = 0.0;
    result.clamped = false;
    result.valid = false;
    if (!LocalExposureIsMeasurable(luminance))
    {
        return result; // 黒は黒のまま
    }
    const float pivot = LocalExposurePivot(params.middleGray, exposure, params.compensationEV);
    result.relative = LocalExposureRelativeLogLuminance(luminance, pivot);
    bool hasBase;
    result.base = LocalExposureSampleBase(params, uv, result.relative, hasBase);
    if (!hasBase)
    {
        return result; // 統計の無い場所は補正しない
    }
    const float shift = LocalExposureBaseCurve(result.base, params.shadowContrast, params.highlightContrast) - result.base;
    const float limited = clamp(shift, -params.maxDarkenEV, params.maxBrightenEV);
    result.clamped = limited != shift;
    result.deltaEV = params.strength * limited;
    result.valid = true;
    return result;
}

/** セル (x, y, z) のバイト位置。 */
public uint LocalExposureCellOffset(uint2 tile, uint bin, uint2 gridSize)
{
    return ((tile.y * gridSize.x + tile.x) * kLocalExposureBins + bin) * kLocalExposureEntryBytes;
}

/** タイル (x, y) の広域 base 用エントリのバイト位置(全セルの後ろ)。 */
public uint LocalExposureTileOffset(uint2 tile, uint2 gridSize)
{
    return (gridSize.x * gridSize.y * kLocalExposureBins + tile.y * gridSize.x + tile.x) * kLocalExposureEntryBytes;
}
