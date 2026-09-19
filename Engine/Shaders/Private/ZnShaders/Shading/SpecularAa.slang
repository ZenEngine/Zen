module "ZnShaders.Shading.SpecularAa";

// 幾何スペキュラアンチエイリアス(GSAA)。1 ピクセルが覆う範囲でシェーディング法線が振れる量
// (= そのピクセルでは解像できない法線分布)を GGX の α² へ畳み込み、遠景・高曲率・高密度
// メッシュで鏡面ハイライトがちらつくのを抑える。TAA に均させるのではなく、ちらつきの原因である
// 「未解像の法線分散」を粗さとして正しく積分に入れる方針。
//
// 海面が既にやっている OceanShading.OceanEffectiveRoughness と考え方は同一で、分散の出どころが
// スペクトルカスケードの mip ではなくスクリーン空間微分になっただけ(合流の式 α² += 分散 も同形)。
//
// 出典:
//  - [Kaplanyan, Hill, Patney, Lefohn 2016] "Filtering Distributions of Normals for Shading
//    Antialiasing", High Performance Graphics 2016(法線分布のフィルタリングとして定式化した原典)
//  - [Tokuyoshi, Kaplanyan 2019] "Improved Geometric Specular Antialiasing", I3D 2019
//    (本実装が採る形と定数。σ² = 0.15915494 はピクセルフィルタの分散、κ = 0.18 は粗さ増加の上限)
//  - [Tokuyoshi, Kaplanyan 2019] "Stable Geometric Specular Antialiasing with Projected-Space
//    NDF Filtering", JCGT Vol.8 No.2(上の拡張版。投影空間で異方に扱う。ここでは等方版のみ採用)

/** ピクセルフィルタの分散 σ²(上記 I3D 2019 の定数)。 */
public static const float kSpecularAaScreenVariance = 0.15915494;

/** 粗さ増加の上限 κ(同上)。これが無いとシルエットや法線の折れ目で過剰に粗くなる。 */
public static const float kSpecularAaThreshold = 0.18;

/**
* 未解像の法線分散を粗さへ畳む。
*
* @param roughness    マテリアルの知覚粗さ(GGX の α = roughness²。エンジン全体の規約)
* @param normalDdx    シェーディング法線のスクリーン x 微分(単位ベクトルの差分)
* @param normalDdy    同 y 微分
* @param strength     0 = 無効(元の粗さをそのまま返す)。1 = 論文どおり。CVar r.SpecularAA.Strength
* @return 畳み込み後の知覚粗さ
*
* 注意: normalDdx/Ddy は**同一プリミティブ内**の微分でなければならない。ラスタ経路の quad は
* ヘルパーレーンも同じ三角形なので暗黙 ddx/ddy で良いが、VisBuffer リゾルブのように 1 quad が
* 複数三角形にまたがる経路では解析的微分を渡すこと(uv の SampleGrad と同じ理由)。
*/
public float FilterRoughnessGeometric(float roughness, float3 normalDdx, float3 normalDdy, float strength)
{
    if (!(strength > 0.0))
    {
        return roughness;
    }
    // α² = roughness⁴(α = roughness² 規約)。論文は α² 空間で加算する。
    const float alpha = roughness * roughness;
    const float alpha2 = alpha * alpha;
    const float filteredAlpha2 = saturate(alpha2 + GeometricSpecularAaKernelAlpha2(normalDdx, normalDdy, strength));
    return sqrt(sqrt(filteredAlpha2));
}

/**
* GGX の α² へ足すカーネル分散(FilterRoughnessGeometric の中身)。粗さへ畳む前の α² 空間の量なので、別の分散
* (海面の未解像傾き分散 OceanEffectiveRoughness / 軸別 α の OceanEffectiveAlphaAniso)と足し合わせられる。
* strength ≤ 0 は 0(無効)。
*/
public float GeometricSpecularAaKernelAlpha2(float3 normalDdx, float3 normalDdy, float strength)
{
    if (!(strength > 0.0))
    {
        return 0.0;
    }
    const float variance = kSpecularAaScreenVariance * strength
        * (dot(normalDdx, normalDdx) + dot(normalDdy, normalDdy));
    return min(2.0 * variance, kSpecularAaThreshold);
}
