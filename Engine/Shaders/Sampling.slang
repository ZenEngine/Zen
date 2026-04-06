module Sampling;

#include "MathConstants.slangh"

/*
 * 球面上の一様サンプリング
 */
public float3 UniformSampleSphere(float2 u)
{
    const float phi = 2.0f * M_PI * u.y;
    const float cosTheta = 1.0f - 2.0f * u.x;
    const float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));

    return float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
}