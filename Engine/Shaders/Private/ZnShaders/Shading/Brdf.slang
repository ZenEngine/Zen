// SPDX-FileCopyrightText: filament
// SPDX-License-Identifier: Apache-2.0

module "ZnShaders.Shading.Brdf";
import ZnShaders.Core.Math;

float D_GGX(float alpha, float NoH) {
    float oneMinusNoHSquared = 1.0 - NoH * NoH;
    float NoHAlpha = NoH * alpha;
    float k = min(alpha / (oneMinusNoHSquared + NoHAlpha * NoHAlpha), 453.5);
    float d = k * k * (1.0 / PI);
    return d;
}
// PBR Diffuse Lighting for GGX+Smith Microsurfaces
float V_SmithGGXCorrelatedFast(float alpha, float NoV, float NoL)
{
    float denominator = lerp(2.0 * NoL * NoV, NoL + NoV, alpha);
    return 0.5 / max(denominator, 0.0000077);
}

float3 F_Schlick(float3 f0, float VoH) 
{
    float f = Pow5(1.0 - VoH);
    return f + f0 * (1.0 - f);
}

public float3 SpecularF(float3 f0, float LoH) 
{
    return F_Schlick(f0, LoH);
} 

public float SpecularV(float alpha, float NoV, float NoL)
{
    return V_SmithGGXCorrelatedFast(alpha, NoV, NoL);
}

public float SpecularD(float alpha, float NoH)
{
    return D_GGX(alpha, NoH);
}

/** 異方性 GGX の D(Heitz 2014 / Burley 2012 の形)。alpha = (接線方向 αt, 従法線方向 αb)、
* ToH/BoH = H の接線・従法線成分。等方(αt = αb)で D_GGX に一致する。 */
public float SpecularDAniso(float2 alpha, float ToH, float BoH, float NoH)
{
    const float2 a = max(alpha, 1e-4);
    const float2 v = float2(ToH, BoH) / a;
    const float d = dot(v, v) + NoH * NoH;
    const float w = 1.0 / (PI * a.x * a.y * d * d);
    return min(w, 453.5 * 453.5 / PI); // D_GGX と同じ上限(鏡面水面の太陽ピークが等方版より暗くならない)
}

/** 異方性 Smith-GGX の可視項 V(高さ相関の近似。等方版 V_SmithGGXCorrelatedFast と同じ 0.5/(Λ 和) 形)。 */
public float SpecularVAniso(float2 alpha, float ToV, float BoV, float NoV, float ToL, float BoL, float NoL)
{
    const float2 a = max(alpha, 1e-4);
    const float lambdaV = NoL * length(float3(a.x * ToV, a.y * BoV, NoV));
    const float lambdaL = NoV * length(float3(a.x * ToL, a.y * BoL, NoL));
    return 0.5 / max(lambdaV + lambdaL, 1e-5);
}

float Fd_Lambert() 
{
    return 1.0 / PI;
}

public float Diffuse()
{
    return Fd_Lambert();
}

/**
* GGX 多重散乱によるエネルギー損失の補償乗数。
*
* 単一散乱のマイクロファセットモデルはマイクロサーフェス上の 2 回目以降の反射を落とすため、
* roughness が上がるほど暗くなる(一様輝度 1 の中に置いた白い金属が灰色に見える)。
* 失われた分 (1 - E) を反射率 f0 で色付けして戻す、というのがこの補償の考え方で、
* 反射を繰り返すたびに f0 が掛かる等比級数の和を閉じた形にすると
*     1 + f0 · (1/E - 1)
* になる。f0 = 1(完全鏡面)なら 1/E でエネルギーが完全に戻り、f0 = 0 なら 1(補償なし)。
*
* directionalAlbedo E = F = 1 としたときの方向アルベド ∫ D·V·NoL dωl。
* Zen では split-sum LUT(EnvBrdfLut.slang)から E = lut.x + lut.y として得る。
* Schlick 分解を f0 = 1 で評価すると F ≡ 1 になるので、scale + bias がそのまま E になる。
*
* 出典:
*  - Christopher Kulla, Alejandro Conty, "Revisiting Physically Based Shading at Imageworks",
*    SIGGRAPH 2017 Course: Physically Based Shading in Theory and Practice.
*    方向アルベドから多重散乱のエネルギーを戻す考え方の初出。
*  - Emmanuel Turquin, "Practical multiple scattering compensation for microfacet models",
*    Unity Technologies, 2019. 単一散乱ローブに乗じる上記の閉形式の出典。
*/
public float3 SpecularEnergyCompensation(float3 f0, float directionalAlbedo)
{
    const float e = max(directionalAlbedo, 1.0e-3);
    return 1.0 + f0 * (1.0 / e - 1.0);
}

/**
* IBL の拡散/鏡面エネルギー分割(多重散乱込み)。split-sum LUT 1 枚から、鏡面の単一散乱・
* 多重散乱・拡散へ渡す残りエネルギーを**一つの整合した式**で求める。
*
* 単一散乱の split-sum(f0·A + B)は、鏡面が持ち去ったエネルギーを拡散から引かないので、
* 拡散 + 鏡面の合計が入射を超える。特に grazing では Fresnel が 1 に近づき、本来消えるべき
* 拡散が満額残って輪郭が白く浮く。ここでは
*   FssEss = 単一散乱の方向アルベド(Fresnel 込み)
*   FmsEms = マイクロサーフェス上の 2 回目以降の反射で戻る分(等比級数の閉じた形)
*   kD     = 1 - FssEss - FmsEms(= 内部へ透過して拡散として出る割合)
* を同じ LUT から導き、合計が 1 を超えないようにする。
*
* 消費側の合成:
*   鏡面 = プリフィルタ放射輝度 × FssEss + 放射照度 × FmsEms(多重散乱は概ね等方なので放射照度で近似)
*   拡散 = 放射照度 × kD × アルベド
*
* kS の Fresnel は roughness で立ち上がりを鈍らせる(粗い面の grazing で単一散乱が過大にならない)。
* F_avg は Schlick の球面平均の解析近似 f0 + (1 - f0)/21。
*
* 出典: Carmelo J. Fdez-Agüera, "A Multiple-Scattering Microfacet Model for Real-Time Image-based
*       Lighting", Journal of Computer Graphics Techniques (JCGT), Vol. 8, No. 1, 2019.
*
* 解析光源(直接光)は放射輝度と放射照度を分けて持てないのでこの分割は成立しない。そちらは
* SpecularEnergyCompensation の乗数を使う(目的は同じ、適用先が違う)。
*/
public struct IblEnergySplit
{
    public float3 singleScatterSpecular; // FssEss: プリフィルタ放射輝度に掛ける
    public float3 multiScatterSpecular;  // FmsEms: 放射照度に掛ける
    public float3 diffuseWeight;         // kD: 放射照度に掛ける(アルベドは呼び出し側)
};

public IblEnergySplit ComputeIblEnergySplit(float3 f0, float roughness, float nDotV, float2 envBrdf)
{
    const float3 fr = max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), f0) - f0;
    const float3 kS = f0 + fr * Pow5(1.0 - nDotV);

    IblEnergySplit split;
    split.singleScatterSpecular = kS * envBrdf.x + envBrdf.y;

    const float ems = max(1.0 - (envBrdf.x + envBrdf.y), 0.0); // 単一散乱の取りこぼし
    const float3 fAvg = f0 + (1.0 - f0) / 21.0;
    split.multiScatterSpecular = split.singleScatterSpecular * fAvg * ems / max(1.0 - fAvg * ems, 1.0e-4);
    split.diffuseWeight = max(1.0 - split.singleScatterSpecular - split.multiScatterSpecular, 0.0);
    return split;
}
