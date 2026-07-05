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

float Fd_Lambert() 
{
    return 1.0 / PI;
}

public float Diffuse()
{
    return Fd_Lambert();
}