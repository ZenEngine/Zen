// スクリーン空間の Hi-Z 走査の正典(SSR と水面の反射が共有する。2 本の写しを持たない)。
// (uv, reverse-Z 深度)空間でレイを進め、セルの最近面(Max ピラミッド)より手前ならセルごとスキップして mip を粗く、
// 潜在ヒットなら細分化、mip0 で実深度(フル解像度)と厚み判定する。
module "ZnShaders.Shading.HiZTrace";

/** 走査の入力(深度 / Hi-Z の SRV と寸法・歩数・厚み)。呼び手が自分の定数から詰める。 */
public struct HiZTraceParams
{
    public uint hzbSrv;          // Texture2D<float>(Max ピラミッド。半解像度)
    public uint depthSrv;        // Texture2D<float>(フル解像度の reverse-Z 深度)
    public uint hzbWidth;        // Hi-Z mip0 の寸法
    public uint hzbHeight;
    public uint hzbMipCount;
    public float2 screenSize;    // フル解像度(mip0 の厚み判定の粒度)
    public uint maxSteps;
    public float cameraNear;     // reverse-Z 無限遠の線形化: viewZ = near / depth
    public float thickness;      // 厚み(ビュー距離 m)
    /**
    * 実深度判定でレイが面の裏へ厚み以上に入っていたら走査を打ち切る(ミス)。出荷タイトルの SSR の標準的な扱い
    * (RenderPipeline.md §2-1-n)。false = 薄い遮蔽物の背後へ抜けたとみなしてテクセル単位で歩き続ける(従来。粗い面のレイが
    * 面に沿って這うと歩数の上限まで使い切る = SSR の Trace の時間の主因だった)。
    */
    public bool stopBehind;
    /**
    * mip0 の実深度判定をセル(半解像度 = 2×2 テクセル)単位で 1 回にし、外れたらセルごと進む(§2-1-n ②。粗い面向け。
    * 交点が 1〜2 テクセルずれても resolve / denoiser が均す)。false = テクセル単位の DDA(鏡面付近)。
    */
    public bool coarseFine;
    /**
    * wave の残存レイ数による打ち切り(FFX SSSR の min_traversal_occupancy と同じ): 走査中の wave でまだ歩いているレイがこの数以下になったら
    * 残りのレイをミスにする(少数の長いレイに wave 全体の時間を使わせない)。0 = 無効。鏡面のレイは呼び手が 0 を渡す(映り込みがそのまま見えるので打ち切らない)。
    */
    public uint minTraversalOccupancy;
    public uint debugFlags;      // 切り分け用(r.SSR.Debug.TraceAblation。通常 0): kHiZDebugSkipFineDda / kHiZDebugNoMipAscent / kHiZDebugCoarseFine
};

/** 切り分け用の旗(時間の内訳を測るためだけ。画は壊れる)。 */
public static const uint kHiZDebugSkipFineDda = 2u;  // mip0 で潜在ヒットなら実深度の厚み判定(テクセル単位の DDA)をせず即ヒット
public static const uint kHiZDebugNoMipAscent = 8u;  // mip を上げない(mip0 のセル単位で進む = Hi-Z の効きを測る)
public static const uint kHiZDebugCoarseFine = 64u;  // 実深度判定を Hi-Z mip0 のセル(半解像度)単位で 1 回だけ行い、外れたらセルを抜ける(テクセル刻みにしない)

float HiZLoad(uint srv, int2 cell, uint mip)
{
    Texture2D<float> texture = (DescriptorHandle<Texture2D<float>>)srv;
    return texture.Load(int3(cell, int(mip)));
}

/** reverse-Z 無限遠: 深度 → ビュー距離。 */
float HiZLinearViewZ(float cameraNear, float depth)
{
    return cameraNear / max(depth, 1.0e-7);
}

/**
* Hi-Z mip の実寸法。D3D の mip チェーンは各段 floor で縮む(NPOT で /2 と一致しない)ため、
* exp2 割りの小数寸法を使うとセル境界が実テクセル境界からずれ、右端/下端で mip 範囲外を
* Load して 0(= Max ピラミッドでは「サーフェスなし」)が返り、レイが実ジオメトリを素通りする。
*/
float2 HiZMipCellCount(HiZTraceParams p, uint mip)
{
    return float2(float(max(p.hzbWidth >> mip, 1u)), float(max(p.hzbHeight >> mip, 1u)));
}

/**
* position が属するセル(cellCount 分割)の境界を出る t(DDA)。origin+direction·t のセグメント基準。
* 返り値には境界を確実に越えるための余白を足す。余白は **越える軸のセル 1 個分の t の 1/1024**
* (uv 位置で見てセル幅の 1/1024 = 4K 幅でも 2.5e-7 > uv の ulp)で、セル寸法と direction に追従させる。
* t 空間固定の ε(旧 1e-5)だと direction.xy が小さい(消失点方向・レイ全長が数セルの)レイで
* 位置が境界を越えられず、同じセルを再評価し続けて maxSteps を使い切る = 偽ミスになっていた。
*/
public float HiZCellExitT(float3 origin, float3 direction, float2 crossOffset, float tMax,
    float2 position, float2 cellCount, float currentT)
{
    const float2 cell = floor(position * cellCount);
    const float2 edge = (cell + crossOffset) / cellCount;
    float exitT = tMax;
    float margin = 0.0;
    if (abs(direction.x) > 1.0e-7)
    {
        const float tx = (edge.x - origin.x) / direction.x;
        if (tx < exitT)
        {
            exitT = tx;
            margin = 1.0 / (cellCount.x * abs(direction.x)) * (1.0 / 1024.0);
        }
    }
    if (abs(direction.y) > 1.0e-7)
    {
        const float ty = (edge.y - origin.y) / direction.y;
        if (ty < exitT)
        {
            exitT = ty;
            margin = 1.0 / (cellCount.y * abs(direction.y)) * (1.0 / 1024.0);
        }
    }
    return max(exitT, currentT) + margin;
}

/**
* (uv, depth) 空間の Hi-Z 走査。origin から direction(正規化不要・終端まで t=1)を進め、
* ヒットで true(outHitUv / outHitT)。reverse-Z: レイがセルの最近サーフェス(Max)より手前
* (depth 大)ならセル全体を安全にスキップ → mip を粗く。潜在ヒットなら mip を細かく、mip0 で厚み判定。
* 開始点はレイの発射面そのもの(rayZ == surfaceZ)とみなし、mip0 の自セルと自テクセルを抜けてから走査する(自己交差防止)。
*/
public bool TraceHiZ(HiZTraceParams p, float3 origin, float3 direction, out float2 outHitUv, out float outHitT)
{
    uint iterations;
    uint cause;
    uint depthReads;
    return TraceHiZCounted(p, origin, direction, outHitUv, outHitT, iterations, cause, depthReads);
}

/** 走査の終わり方(切り分け用の統計)。 */
public static const uint kHiZEndHit = 0u;        // ヒット
public static const uint kHiZEndOffscreen = 1u;  // 画面外へ出た(t が上限に届いた)
public static const uint kHiZEndBudget = 2u;     // 歩数の上限
public static const uint kHiZEndBehind = 3u;     // 面の裏へ厚み以上に入った(stopBehind)
public static const uint kHiZEndOccupancy = 4u;  // wave の残存レイ数による打ち切り

/** TraceHiZ + 使った反復数と終わり方(切り分け用の統計。通常の呼び手は TraceHiZ)。 */
public bool TraceHiZCounted(HiZTraceParams p, float3 origin, float3 direction, out float2 outHitUv, out float outHitT,
    out uint outIterations, out uint outCause, out uint outDepthReads)
{
    outHitUv = float2(0.0, 0.0);
    outHitT = 0.0;
    outIterations = 0;
    outCause = kHiZEndOffscreen;
    outDepthReads = 0;

    // uv 範囲 [0,1] へのクリップ(スクリーン外へ出る t を上限に)。
    float tMax = 1.0;
    if (abs(direction.x) > 1.0e-7)
    {
        const float edge = direction.x > 0.0 ? 1.0 : 0.0;
        tMax = min(tMax, (edge - origin.x) / direction.x);
    }
    if (abs(direction.y) > 1.0e-7)
    {
        const float edge = direction.y > 0.0 ? 1.0 : 0.0;
        tMax = min(tMax, (edge - origin.y) / direction.y);
    }
    if (tMax <= 0.0)
    {
        return false;
    }

    const float2 hzbSize = float2(float(p.hzbWidth), float(p.hzbHeight));
    const float2 crossOffset = float2(direction.x >= 0.0 ? 1.0 : 0.0, direction.y >= 0.0 ? 1.0 : 0.0);

    // 自己交差よけ: Hi-Z mip0 のセルと発射元のフル解像度テクセルの**両方**を抜けてから走査する。
    // Hi-Z は 2 冪へ縮めた格子(1080p の縦なら 1 セル = 1.0547 テクセル)で境界がテクセル境界と揃わないため、
    // セルだけ抜けても発射元テクセルの中に残ることがある。そこで mip0 の厚み判定が自テクセル(中心の深度)と比べ、
    // 浅い角度で見る面(床)はテクセル内の深度勾配で「面の奥」と判定されて自分に当たる → 背面ヒット棄却で黒く抜け、
    // ずれの位相の周期(1 / 0.0547 ≈ 18 行)で反射が横縞に途切れていた。
    uint mip = 0;
    float t = max(HiZCellExitT(origin, direction, crossOffset, tMax, origin.xy, hzbSize, 1.0e-4),
        HiZCellExitT(origin, direction, crossOffset, tMax, origin.xy, p.screenSize, 1.0e-4));

    [loop]
    for (uint iteration = 0; iteration < p.maxSteps && t < tMax; ++iteration)
    {
        outIterations = iteration + 1;
        if (p.minTraversalOccupancy != 0 && WaveActiveCountBits(true) <= p.minTraversalOccupancy)
        {
            outCause = kHiZEndOccupancy;
            return false; // wave に残っているレイが少ない → 残りはミス(FFX SSSR と同じ)
        }
        const float3 pos = origin + direction * t;
        const float2 cellCount = HiZMipCellCount(p, mip);
        const int2 cell = clamp(int2(floor(pos.xy * cellCount)), int2(0, 0), int2(cellCount) - 1);
        const float tExit = HiZCellExitT(origin, direction, crossOffset, tMax, pos.xy, cellCount, t);

        const float cellClosest = HiZLoad(p.hzbSrv, cell, mip); // セル内の最近サーフェス(Max)
        ++outDepthReads;
        // セル区間内でレイが最も奥へ行く点(深度が最小になる側)で比較する = 保守的。
        const float zAtExit = origin.z + direction.z * min(tExit, tMax);
        const float zDeepest = min(pos.z, zAtExit);

        if (zDeepest > cellClosest)
        {
            // セル区間全体が最近サーフェスより手前 → セルをスキップして粗く。
            t = tExit;
            mip = (p.debugFlags & kHiZDebugNoMipAscent) != 0 ? 0u : min(mip + 1, p.hzbMipCount - 1);
            continue;
        }
        if (mip > 0)
        {
            mip -= 1; // 潜在ヒット → 細分化(前進しない)
            continue;
        }
        if ((p.debugFlags & kHiZDebugSkipFineDda) != 0)
        {
            outHitUv = pos.xy;
            outHitT = t;
            outCause = kHiZEndHit;
            return true;
        }

        // mip0: フル解像度テクセル単位の DDA で厚み判定(Hi-Z mip0 は半解像度なので最終判定は実深度)。
        // 判定はテクセル区間 [pos.z, zAtExitFine] 全体で行う(入口 1 点だけだと、掠めるレイや深度勾配の
        // 急な面でテクセル内部の交差を取りこぼして穴になる)。区間の粒度を深度サンプルと同じ
        // 1 テクセルに揃えるのが重要: 半解像度セル区間を入口 1 サンプルと比べると、床すれすれの
        // レイが「先の区間の深度到達」を「手前のテクセルの床」と誤マッチして自己ヒットする。
        const int2 pixel = clamp(int2(pos.xy * p.screenSize), int2(0, 0), int2(p.screenSize) - 1);
        const float tExitFine = HiZCellExitT(origin, direction, crossOffset, tMax, pos.xy, p.screenSize, t);
        const float surface = HiZLoad(p.depthSrv, pixel, 0u);
        ++outDepthReads;
        const float zAtExitFine = origin.z + direction.z * min(tExitFine, tMax);
        const float surfaceLinear = HiZLinearViewZ(p.cameraNear, surface);
        const float rayNearLinear = HiZLinearViewZ(p.cameraNear, max(pos.z, zAtExitFine)); // 区間内で最も手前
        const float rayFarLinear = HiZLinearViewZ(p.cameraNear, min(pos.z, zAtExitFine)); // 区間内で最も奥
        if (surface > 0.0 && rayFarLinear >= surfaceLinear - 1.0e-4
            && rayNearLinear <= surfaceLinear + p.thickness)
        {
            outHitUv = pos.xy;
            outHitT = t;
            outCause = kHiZEndHit;
            return true;
        }
        if (p.stopBehind && surface > 0.0 && rayNearLinear > surfaceLinear + p.thickness)
        {
            outCause = kHiZEndBehind;
            return false; // 面の裏へ厚み以上に入った → 打ち切り(ミス。合成はプローブ / 空へ落ちる)
        }
        // 手前にいる(半解像度セルの偽陽性)か、stopBehind でなく薄い遮蔽物の背後へ抜けた → 1 テクセル(coarseFine ならセル)進んで続行
        // (スキップ可能になれば次の反復で Hi-Z が再び粗くする)。
        t = (p.coarseFine || (p.debugFlags & kHiZDebugCoarseFine) != 0) ? tExit : tExitFine;
    }
    outCause = t < tMax ? kHiZEndBudget : kHiZEndOffscreen;
    return false;
}

// @thirdparty Begin - FidelityFX-SDK
// 比較用(RenderPipeline.md §2-1-n・r.SSR.TraceKernel 1): AMD FidelityFX SDK v1.1.4 の SSSR の階層走査
// (sdk/include/FidelityFX/gpu/sssr/ffx_sssr_intersect.h の FFX_SSSR_InitialAdvanceRay / FFX_SSSR_AdvanceRay /
// FFX_SSSR_HierarchicalRaymarch)を Slang へ移したもの。入力は Zen と同じ (uv, reverse-Z 深度) 空間のレイと Max の Hi-Z。
// Zen の深度ピラミッド(mip0 = 半解像度)へ写すため、FFX の mip 0 = フル解像度の深度、mip k(k ≥ 1)= Hi-Z の mip k−1 とする。
// 変更点: 深度の読み方(Zen の寸法 = 2 冪に切り上げた半解像度の格子)、mip の上限(Zen の全 mip)、終わり方の分類を足した。
// ヒットの最終判定(厚み・背面・画面端)は呼び手が Zen と同じものを使う(ffx の ValidateHit は使わない)。
// 元: Copyright (C) 2024 Advanced Micro Devices, Inc. MIT License(全文は Passes/SsrDenoise.slang の @thirdparty ブロック、
// および同フォルダの FidelityFX-SDK.tps)。
static const float kFfxFloatMax = 3.402823466e+38;

float2 FfxMipResolution(HiZTraceParams p, int mip)
{
    return mip <= 0 ? p.screenSize : HiZMipCellCount(p, uint(mip - 1));
}

float FfxLoadDepth(HiZTraceParams p, int2 cell, int mip)
{
    if (mip <= 0)
    {
        return HiZLoad(p.depthSrv, clamp(cell, int2(0, 0), int2(p.screenSize) - 1), 0u);
    }
    const uint hzbMip = uint(mip - 1);
    return HiZLoad(p.hzbSrv, clamp(cell, int2(0, 0), int2(HiZMipCellCount(p, hzbMip)) - 1), hzbMip);
}

void FfxInitialAdvanceRay(float3 origin, float3 direction, float3 invDirection, float2 mipResolution, float2 mipResolutionInv,
    float2 floorOffset, float2 uvOffset, out float3 position, out float currentT)
{
    const float2 mipPosition = mipResolution * origin.xy;
    float2 xyPlane = floor(mipPosition) + floorOffset;
    xyPlane = xyPlane * mipResolutionInv + uvOffset;
    const float2 t = xyPlane * invDirection.xy - origin.xy * invDirection.xy;
    currentT = min(t.x, t.y);
    position = origin + currentT * direction;
}

bool FfxAdvanceRay(float3 origin, float3 direction, float3 invDirection, float2 mipPosition, float2 mipResolutionInv,
    float2 floorOffset, float2 uvOffset, float surfaceZ, inout float3 position, inout float currentT)
{
    float2 xyPlane = floor(mipPosition) + floorOffset;
    xyPlane = xyPlane * mipResolutionInv + uvOffset;
    const float3 boundaryPlanes = float3(xyPlane, surfaceZ);
    float3 t = boundaryPlanes * invDirection - origin * invDirection;
    t.z = direction.z < 0.0 ? t.z : kFfxFloatMax; // reverse-Z: 深度が小さくなる向きだけ面の平面を見る
    const float tMin = min(min(t.x, t.y), t.z);
    const bool aboveSurface = surfaceZ < position.z; // reverse-Z: 大きいほど手前
    const bool skippedTile = asuint(tMin) != asuint(t.z) && aboveSurface;
    currentT = aboveSurface ? tMin : currentT;
    position = origin + currentT * direction;
    return skippedTile;
}

/**
* FFX SSSR の階層走査(比較用)。終わり方: 最詳細 mip の面を跨いだ(候補ヒット → 呼び手が実深度と厚みで判定)/ 画面外 / 歩数の上限 / wave 残存。
* FFX は面を跨いだ位置でその都度止まる = 面の裏へ入ったレイがそのまま歩き続けることはない(Zen の stopBehind=0 に相当する条件は作れない)。
*/
public bool TraceHiZFfx(HiZTraceParams p, float3 origin, float3 direction, out float2 outHitUv, out float outHitT,
    out uint outIterations, out uint outCause, out uint outDepthReads)
{
    outHitUv = float2(0.0, 0.0);
    outHitT = 0.0;
    outIterations = 0;
    outCause = kHiZEndOffscreen;
    outDepthReads = 0;

    const float3 invDirection = float3(
        direction.x != 0.0 ? 1.0 / direction.x : kFfxFloatMax,
        direction.y != 0.0 ? 1.0 / direction.y : kFfxFloatMax,
        direction.z != 0.0 ? 1.0 / direction.z : kFfxFloatMax);
    const int mostDetailedMip = 0;
    const int maxMip = int(p.hzbMipCount); // FFX の mip k = Zen の Hi-Z mip k−1。Zen と同じ全段を使う(FFX は 6 で止める)
    int mip = mostDetailedMip;
    float2 mipResolution = FfxMipResolution(p, mip);
    float2 mipResolutionInv = 1.0 / mipResolution;
    float2 uvOffset = 0.005 * exp2(float(mostDetailedMip)) / p.screenSize;
    uvOffset.x = direction.x < 0.0 ? -uvOffset.x : uvOffset.x;
    uvOffset.y = direction.y < 0.0 ? -uvOffset.y : uvOffset.y;
    const float2 floorOffset = float2(direction.x < 0.0 ? 0.0 : 1.0, direction.y < 0.0 ? 0.0 : 1.0);

    float currentT;
    float3 position;
    FfxInitialAdvanceRay(origin, direction, invDirection, mipResolution, mipResolutionInv, floorOffset, uvOffset, position, currentT);

    bool exitDueToLowOccupancy = false;
    uint i = 0;
    [loop]
    while (i < p.maxSteps && mip >= mostDetailedMip && !exitDueToLowOccupancy)
    {
        if (any(position.xy < float2(0.0, 0.0)) || any(position.xy > float2(1.0, 1.0)))
        {
            break; // 画面外(FFX は ValidateHit で棄却する。終わり方を分けるためここで止める)
        }
        const float2 mipPosition = mipResolution * position.xy;
        const float surfaceZ = FfxLoadDepth(p, int2(mipPosition), mip);
        ++outDepthReads;
        exitDueToLowOccupancy = p.minTraversalOccupancy != 0 && WaveActiveCountBits(true) <= p.minTraversalOccupancy;
        const bool skippedTile = FfxAdvanceRay(origin, direction, invDirection, mipPosition, mipResolutionInv, floorOffset, uvOffset, surfaceZ, position, currentT);
        const bool nextMipIsOutOfRange = skippedTile && mip >= maxMip;
        if (!nextMipIsOutOfRange)
        {
            mip += skippedTile ? 1 : -1;
            mipResolution = FfxMipResolution(p, max(mip, 0));
            mipResolutionInv = 1.0 / mipResolution;
        }
        ++i;
    }
    outIterations = i;
    outHitUv = position.xy;
    outHitT = currentT;
    if (exitDueToLowOccupancy)
    {
        outCause = kHiZEndOccupancy;
        return false;
    }
    if (any(position.xy < float2(0.0, 0.0)) || any(position.xy > float2(1.0, 1.0)))
    {
        outCause = kHiZEndOffscreen;
        return false;
    }
    if (mip >= mostDetailedMip)
    {
        outCause = kHiZEndBudget;
        return false;
    }
    // 最詳細 mip の面を跨いだ → Zen と同じ実深度 + 厚みの判定(レイが面の手前〜厚みの中にあるか)。
    const int2 pixel = clamp(int2(position.xy * p.screenSize), int2(0, 0), int2(p.screenSize) - 1);
    const float surface = HiZLoad(p.depthSrv, pixel, 0u);
    ++outDepthReads;
    const float surfaceLinear = HiZLinearViewZ(p.cameraNear, surface);
    const float rayLinear = HiZLinearViewZ(p.cameraNear, position.z);
    if (surface > 0.0 && rayLinear >= surfaceLinear - 1.0e-4 && rayLinear <= surfaceLinear + p.thickness)
    {
        outCause = kHiZEndHit;
        return true;
    }
    outCause = kHiZEndBehind; // 面を跨いだが厚みの外(FFX は信頼度 0 にする)
    return false;
}
// @thirdparty End - FidelityFX-SDK
