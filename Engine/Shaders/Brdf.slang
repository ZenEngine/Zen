module Brdf;
#include "MathConstants.slangh"

public float Pow2(float x)
{
	return x * x;
}

public float Pow3(float x)
{
	return x*x*x;
}

public float Pow4(float x)
{
	float xx = x*x;
	return xx * xx;
}

public float Pow5(float x)
{
	float xx = x*x;
	return xx * xx * x;
}

public float D_Ggx(float a2, float NoH)
{
	float d = ( NoH * a2 - NoH ) * NoH + 1.0f;
	return a2 / ( M_PI*d*d );
}

//------------------------------------------------------------------------------
// Diffuse BRDF implementations
//------------------------------------------------------------------------------
public half3 Diffuse_Lambert(half3 diffuseColor)
{
	return diffuseColor * (half)M_1_PI;
}

// [Heitz 2014, "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs"]
public float Vis_SmithGGXCorrelatedFast(float roughness, float NoV, float NoL)
{
	float a = roughness;
	float vis_SmithV = NoL * ( NoV * ( 1.0f - a ) + a );
	float vis_SmithL = NoV * ( NoL * ( 1.0f - a ) + a );
	return 0.5f * rcp( vis_SmithV + vis_SmithL );
}

// [Schlick 1994, "An Inexpensive BRDF Model for Physically-Based Rendering"]
public float3 F_Schlick(float3 specularColor, float VoH)
{
	float f = Pow5( 1.0f - VoH );
	// @TODO
	return f + specularColor * (1.0f - f);
}