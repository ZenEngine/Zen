// 植生の風の式(資源を読まない純関数 = CPU 単体テスト対象)。**変位の本体**と、カリングが境界を広げるのに使う
// **変位の上界**を同じ係数から作る(片方だけ変えると上界が外れるので、係数はここの定数 1 か所)。
// 読み込み・インスタンスフラグの解釈は ZnShaders.Scene.FoliageWind。設計: Docs/Design/MeshletRevision.md A2。
module "ZnShaders.Scene.FoliageWindMath";

import ZnShaders.Core.Math;

/** 幹の曲げ: 先端(h = 1)の変位 = 半径 × これ × 振幅。 */
public static const float kFoliageWindTrunkBend = 0.03;
/** 枝の揺れ: 変位の振れ幅 = 半径 × これ × 振幅 × h。 */
public static const float kFoliageWindBranchSway = 0.012;
/** 枝の揺れの端で下がる量(揺れに対する比)。 */
public static const float kFoliageWindBranchDroop = 0.35;
/** 葉の細動: 重心まわりの回転角の振れ幅 = これ × 振幅(rad)。 */
public static const float kFoliageWindLeafAngle = 0.12;
/** 変位の式が使う半径の下限。 */
public static const float kFoliageWindMinRadius = 1e-3;

// ロドリゲスの回転(単位軸 axis まわりに angle)。
float3 FoliageWindRotateAroundAxis(float3 v, float3 axis, float angle)
{
    float s, c;
    sincos(angle, s, c);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

/**
* 風で動いた後の位置(オブジェクト空間)。
* pivotOffset = 要素重心 - 頂点位置 / phase = 要素の位相 0..1 / kind = 0 幹・枝, 1 葉。
* windLocal = オブジェクト空間の風向(単位)/ boundsCenterRadius = インスタンスのローカル球。
* speed・strength はインスタンスごとの倍率を掛けた後の値。strength <= 0 は呼び出し側が弾く。
*/
public float3 FoliageWindDisplace(float3 positionLocal, float3 pivotOffset, float phase, uint kind,
    float3 windLocal, float4 boundsCenterRadius, float instancePhase, float time, float speed, float gust, float strength)
{
    const float3 pivot = positionLocal + pivotOffset;
    const float radius = max(boundsCenterRadius.w, kFoliageWindMinRadius);
    const float baseY = boundsCenterRadius.y - radius;
    const float h = saturate((pivot.y - baseY) / (2.0 * radius));
    const float gustFactor = 1.0 + gust * sin(time * (0.35 + 0.15 * speed) + instancePhase);
    const float amplitude = strength * gustFactor;

    // 1. 幹の曲げ(風下へ。h² で先端ほど)。
    float3 displacement = windLocal * (h * h * radius * kFoliageWindTrunkBend * amplitude);
    // 2. 枝の揺れ(要素位相 + 幹からの距離で位相がずれる)。
    const float radial = length((pivot - boundsCenterRadius.xyz).xz);
    const float sway = sin(time * (1.3 + 0.7 * speed) + phase * TWO_PI + radial * 0.8 + instancePhase)
        * radius * kFoliageWindBranchSway * amplitude * h;
    displacement += windLocal * sway;
    displacement.y -= abs(sway) * kFoliageWindBranchDroop; // 揺れの端で僅かに垂れる(弧を描く)
    // 3. 葉の細動(重心まわりの剛体回転。風向と上向きに直交する軸)。
    float3 p = positionLocal;
    if (kind == 1)
    {
        float3 axis = cross(windLocal, float3(0.0, 1.0, 0.0));
        const float axisLength = length(axis);
        axis = axisLength > 1e-4 ? axis / axisLength : float3(1.0, 0.0, 0.0);
        const float angle = sin(time * (3.5 + 2.5 * speed) + phase * 12.566 + pivot.x * 2.0)
            * kFoliageWindLeafAngle * amplitude;
        p = pivot + FoliageWindRotateAroundAxis(positionLocal - pivot, axis, angle);
    }
    return p + displacement;
}

/** 振幅 |strength × (1 + gust·sin(…))| の上界(strength = 倍率を掛ける前の風の強さ)。無風(strength <= 0)は 0。 */
public float FoliageWindAmplitudeBound(float strength, float gust)
{
    return strength > 0.0 ? strength * (1.0 + abs(gust)) : 0.0;
}

/**
* |FoliageWindDisplace(p, …) - p| の上界(オブジェクト空間の長さ)。
* amplitudeBound = インスタンスの倍率を掛けた後の振幅の上界 / leafReach = 葉の頂点から要素重心までの最大距離。
*  - 幹: 単位ベクトル × h²·R·bend·A(h <= 1)
*  - 枝: 単位ベクトル × sway + 下向き droop·|sway| → 三角不等式で (1 + droop)·R·sway·A
*  - 葉: 重心まわりの回転 = 弦の長さ 2·ℓ·sin(|θ|/2)。|θ| >= π では直径 2·ℓ が最大
* 末尾の係数は float の丸めの余白。
*/
public float FoliageWindMaxDisplacement(float instanceRadius, float amplitudeBound, float leafReach)
{
    if (amplitudeBound <= 0.0)
    {
        return 0.0;
    }
    const float radius = max(instanceRadius, kFoliageWindMinRadius);
    const float bend = (kFoliageWindTrunkBend + kFoliageWindBranchSway * (1.0 + kFoliageWindBranchDroop)) * radius * amplitudeBound;
    const float leaf = 2.0 * leafReach * sin(min(0.5 * kFoliageWindLeafAngle * amplitudeBound, HALF_PI));
    return (bend + leaf) * 1.0001;
}
