#pragma once
#include <ZnCore/Math/Vector3.h>

namespace zen
{
    inline Vector3f NormalizeCloudSunDirection(const Vector3f& direction) noexcept
    {
        // Ray/sphere intersections and angular cache thresholds require a unit vector.
        return direction.LengthSquared() > 1.0e-12f
            ? direction.NormalizedUnsafe() : Vector3f{ 0.0f, 1.0f, 0.0f };
    }
}
