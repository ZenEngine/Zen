module "ZnShaders.VolumetricClouds.CloudMath";

// Texture-independent production math, also executed by the Slang CPU tests.
public float3 CloudGridPositionKm(float2 xy, float planetRadiusKm, float altitudeKm)
{
    const float radius = planetRadiusKm + altitudeKm;
    return float3(xy, sqrt(max(radius * radius - dot(xy, xy), 0.0)));
}

public float CloudGridAltitudeUv(float3 positionKm, float planetRadiusKm, float minKm, float maxKm)
{
    return (length(positionKm) - planetRadiusKm - minKm) / max(maxKm - minKm, 0.001);
}

public float CloudGridEdgeWeight(float2 uv)
{
    const float edge = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
    return smoothstep(0.02, 0.08, edge);
}

public float CloudNoiseComposite(float4 noise, float dp, float detailType, float billowyScale)
{
    const float wispy = lerp(noise.r, noise.g, dp);
    const float billowy = lerp(noise.b * 0.3, noise.a * 0.3, pow(dp, 0.25)) * billowyScale;
    return lerp(wispy, billowy, detailType);
}

public float CloudDensityFromComposite(float composite, float dp)
{
    return saturate(composite - (1.0 - dp));
}

public float CloudMarchStepKm(float proposedKm, float remainingKm)
{
    return min(max(proposedKm, 0.0), max(remainingKm, 0.0));
}

public float CloudStepOpacity(float density, float extinction, float stepKm)
{
    return 1.0 - exp(-density * extinction * stepKm);
}

public uint2 CloudSubPixelOffset(uint subPixelIndex, uint divisor)
{
    if (divisor <= 1u)
    {
        return uint2(0u, 0u);
    }
    if (divisor == 2u)
    {
        static const uint2 kOrder4[4] = { uint2(0u, 0u), uint2(1u, 1u), uint2(1u, 0u), uint2(0u, 1u) };
        return kOrder4[subPixelIndex & 3u];
    }
    static const uint2 kOrder16[16] = {
        uint2(0u, 0u), uint2(2u, 2u), uint2(2u, 0u), uint2(0u, 2u),
        uint2(1u, 1u), uint2(3u, 3u), uint2(3u, 1u), uint2(1u, 3u),
        uint2(1u, 0u), uint2(3u, 2u), uint2(3u, 0u), uint2(1u, 2u),
        uint2(0u, 1u), uint2(2u, 3u), uint2(2u, 1u), uint2(0u, 3u),
    };
    return kOrder16[subPixelIndex & 15u];
}

