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