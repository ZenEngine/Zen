// スクリーン空間の Hi-Z 走査の正典(SSR と水面の反射が共有する。2 本の写しを持たない)。
// (uv, reverse-Z 深度)空間でレイを進め、Max ピラミッド(セルの最近面)を使って手前ならセルごとスキップして mip を粗く、
// 潜在ヒットなら細かくし、最詳細 mip(フル解像度の深度)の面を跨いだ所で止まる。走査の本体は FidelityFX SSSR の階層走査
// (下の @thirdparty ブロック。2026-11-09 に Zen 版から置き換え: 反復数・読み出し回数は同じで反復本体が軽い。RenderPipeline.md §2-1-n)。
// ヒットの最終判定(厚み)は走査の後に 1 回、背面・画面端・交点色は呼び手。
module "ZnShaders.Shading.HiZTrace";

/** 走査の入力(深度 / Hi-Z の SRV と寸法・歩数・厚み)。呼び手が自分の定数から詰める。 */
public struct HiZTraceParams
{
    public uint hzbSrv;          // Texture2D<float>(Max ピラミッド。半解像度)
    public uint depthSrv;        // Texture2D<float>(フル解像度の reverse-Z 深度)
    public uint hzbWidth;        // Hi-Z mip0 の寸法
    public uint hzbHeight;
    public uint hzbMipCount;
    public float2 screenSize;    // フル解像度(最詳細 mip の格子)
    public uint maxSteps;
    public float cameraNear;     // reverse-Z 無限遠の線形化: viewZ = near / depth
    public float thickness;      // 厚み(ビュー距離 m)。面を跨いだレイが面の奥へこれ以上入っていたらミス
    /**
    * wave の残存レイ数による打ち切り(FFX SSSR の min_traversal_occupancy): 走査中の wave でまだ歩いているレイがこの数以下になったら
    * 残りのレイをミスにする(少数の長いレイに wave 全体の時間を使わせない)。0 = 無効。鏡面のレイは呼び手が 0 を渡す。
    */
    public uint minTraversalOccupancy;
    /**
    * 最詳細 mip(FFX SSSR の most_detailed_mip): 0 = フル解像度の深度で面を跨ぐ位置を決める、1 = Hi-Z の mip 0(半解像度の最近面)で決める。
    * 粗い面は 1 にして半解像度で止め、ずれは resolve / denoiser に任せる(FFX の既定)。鏡面は 0。発射元の深度もこの mip から読む。
    */
    public uint mostDetailedMip;
};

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

/** 走査の終わり方(切り分け用の統計)。 */
public static const uint kHiZEndHit = 0u;        // ヒット
public static const uint kHiZEndOffscreen = 1u;  // 画面外へ出た(t が上限に届いた)
public static const uint kHiZEndBudget = 2u;     // 歩数の上限
public static const uint kHiZEndBehind = 3u;     // 面の裏へ厚み以上に入った(厚みの外)
public static const uint kHiZEndOccupancy = 4u;  // wave の残存レイ数による打ち切り

/** 走査(ヒットで true。outHitUv / outHitT)。統計が要る呼び手は TraceHiZCounted。 */
public bool TraceHiZ(HiZTraceParams p, float3 origin, float3 direction, out float2 outHitUv, out float outHitT)
{
    uint iterations;
    uint cause;
    uint depthReads;
    float surfaceDistance;
    return TraceHiZCounted(p, origin, direction, outHitUv, outHitT, iterations, cause, depthReads, surfaceDistance);
}

// @thirdparty Begin - FidelityFX-SDK
// 走査の本体(RenderPipeline.md §2-1-n。2026-11-09 に Zen 版から置き換え): AMD FidelityFX SDK v1.1.4 の SSSR の階層走査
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
* FFX SSSR の階層走査 + 使った反復数・終わり方・深度読み出し回数(切り分け用の統計)。終わり方: 最詳細 mip の面を跨いだ(候補ヒット → 呼び手が実深度と厚みで判定)/ 画面外 / 歩数の上限 / wave 残存。
* FFX は面を跨いだ位置でその都度止まる = 面の裏へ入ったレイがそのまま歩き続けることはない(薄い遮蔽物の背後へ抜けて歩き続けることはない)。
*/
public bool TraceHiZCounted(HiZTraceParams p, float3 originIn, float3 direction, out float2 outHitUv, out float outHitT,
    out uint outIterations, out uint outCause, out uint outDepthReads, out float outSurfaceDistance)
{
    outHitUv = float2(0.0, 0.0);
    outHitT = 0.0;
    outIterations = 0;
    outCause = kHiZEndOffscreen;
    outDepthReads = 0;
    outSurfaceDistance = 0.0;
    const int mostDetailedMip = int(p.mostDetailedMip);
    // 発射元の深度は最詳細 mip から読む(FFX と同じ。mip 1 なら半解像度セルの最近面 = 面の少し手前から出る)。
    float3 origin = originIn;
    if (mostDetailedMip > 0)
    {
        origin.z = FfxLoadDepth(p, int2(origin.xy * FfxMipResolution(p, mostDetailedMip)), mostDetailedMip);
        ++outDepthReads;
    }

    const float3 invDirection = float3(
        direction.x != 0.0 ? 1.0 / direction.x : kFfxFloatMax,
        direction.y != 0.0 ? 1.0 / direction.y : kFfxFloatMax,
        direction.z != 0.0 ? 1.0 / direction.z : kFfxFloatMax);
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
    // 最詳細 mip の面を跨いだ → その mip の深度と厚みで判定(レイが面の手前〜厚みの中にあるか)。面との線形距離は呼び手が
    // 信頼度(1 − smoothstep(0, 厚み, 距離))² に使う(FFX の ValidateHit)。
    const float surface = FfxLoadDepth(p, int2(position.xy * FfxMipResolution(p, mostDetailedMip)), mostDetailedMip);
    ++outDepthReads;
    const float surfaceLinear = HiZLinearViewZ(p.cameraNear, surface);
    const float rayLinear = HiZLinearViewZ(p.cameraNear, position.z);
    if (surface > 0.0 && rayLinear >= surfaceLinear - 1.0e-4 && rayLinear <= surfaceLinear + p.thickness)
    {
        outSurfaceDistance = max(rayLinear - surfaceLinear, 0.0);
        outCause = kHiZEndHit;
        return true;
    }
    outCause = kHiZEndBehind; // 面を跨いだが厚みの外(FFX は信頼度 0 にする)
    return false;
}
// @thirdparty End - FidelityFX-SDK
