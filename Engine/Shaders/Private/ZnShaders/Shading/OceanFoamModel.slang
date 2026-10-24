// **FFT 海洋: 泡(白波)の発生式**。蓄積 CS(Passes/OceanFoam.slang)と表示側の瞬時値
// (Shading/OceanShading.slang)の**唯一の定義**。両者は同じ Jacobian・同じ定数を入れる。
// 定数の出所は OceanSimulation::kFoamSharpen / kFoamCrestBias(C++ 側の単一の真実)。
//
// 依存を持たないのは意図的: OceanShading は静的サンプラを宣言する ZenMaterial を import するため、
// CS 側がそれを取り込むと s3 の二重宣言になる。ここには純関数だけを置く。
module "ZnShaders.Shading.OceanFoamModel";

/**
* 泡の発生量 [0,1]。
*   jacobian       3(+うねり)カスケード合成の変位ヤコビアン(< 1 = 圧縮 = 砕波)
*   height         風波のみの水面高さ(うねりは砕けないので除く)
*   threshold      J < threshold で発生
*   softness       しきい値の軟らかさ
*   sharpen        発生域を細くする指数
*   crestBias      高さ 0 での下駄
*   invHeightBound 1 / 風波の振幅上限
* 高さ項の ×2.5: 上限は 6σ の合算なので実際の波頭は 0.2〜0.4 程度。2.5 倍で波頭がほぼ 1 に届き、
* 平均面以下は crestBias だけが残る(谷での誤発生を抑える)。
*/
public float OceanFoamSource(float jacobian, float height, float threshold, float softness,
    float sharpen, float crestBias, float invHeightBound)
{
    const float source = pow(saturate((threshold - jacobian) / max(softness, 1e-4)), sharpen);
    return source * saturate(crestBias + height * invHeightBound * 2.5);
}
