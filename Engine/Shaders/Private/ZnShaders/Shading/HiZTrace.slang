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
    outHitUv = float2(0.0, 0.0);
    outHitT = 0.0;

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
        const float3 pos = origin + direction * t;
        const float2 cellCount = HiZMipCellCount(p, mip);
        const int2 cell = clamp(int2(floor(pos.xy * cellCount)), int2(0, 0), int2(cellCount) - 1);
        const float tExit = HiZCellExitT(origin, direction, crossOffset, tMax, pos.xy, cellCount, t);

        const float cellClosest = HiZLoad(p.hzbSrv, cell, mip); // セル内の最近サーフェス(Max)
        // セル区間内でレイが最も奥へ行く点(深度が最小になる側)で比較する = 保守的。
        const float zAtExit = origin.z + direction.z * min(tExit, tMax);
        const float zDeepest = min(pos.z, zAtExit);

        if (zDeepest > cellClosest)
        {
            // セル区間全体が最近サーフェスより手前 → セルをスキップして粗く。
            t = tExit;
            mip = min(mip + 1, p.hzbMipCount - 1);
            continue;
        }
        if (mip > 0)
        {
            mip -= 1; // 潜在ヒット → 細分化(前進しない)
            continue;
        }

        // mip0: フル解像度テクセル単位の DDA で厚み判定(Hi-Z mip0 は半解像度なので最終判定は実深度)。
        // 判定はテクセル区間 [pos.z, zAtExitFine] 全体で行う(入口 1 点だけだと、掠めるレイや深度勾配の
        // 急な面でテクセル内部の交差を取りこぼして穴になる)。区間の粒度を深度サンプルと同じ
        // 1 テクセルに揃えるのが重要: 半解像度セル区間を入口 1 サンプルと比べると、床すれすれの
        // レイが「先の区間の深度到達」を「手前のテクセルの床」と誤マッチして自己ヒットする。
        const int2 pixel = clamp(int2(pos.xy * p.screenSize), int2(0, 0), int2(p.screenSize) - 1);
        const float tExitFine = HiZCellExitT(origin, direction, crossOffset, tMax, pos.xy, p.screenSize, t);
        const float surface = HiZLoad(p.depthSrv, pixel, 0u);
        const float zAtExitFine = origin.z + direction.z * min(tExitFine, tMax);
        const float surfaceLinear = HiZLinearViewZ(p.cameraNear, surface);
        const float rayNearLinear = HiZLinearViewZ(p.cameraNear, max(pos.z, zAtExitFine)); // 区間内で最も手前
        const float rayFarLinear = HiZLinearViewZ(p.cameraNear, min(pos.z, zAtExitFine)); // 区間内で最も奥
        if (surface > 0.0 && rayFarLinear >= surfaceLinear - 1.0e-4
            && rayNearLinear <= surfaceLinear + p.thickness)
        {
            outHitUv = pos.xy;
            outHitT = t;
            return true;
        }
        // 薄い遮蔽物の背後へ抜けた(または半解像度セルの偽陽性)→ 1 テクセル進んで続行
        // (スキップ可能になれば次の反復で Hi-Z が再び粗くする)。
        t = tExitFine;
    }
    return false;
}
