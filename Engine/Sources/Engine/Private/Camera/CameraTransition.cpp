#include <ZnEngine/Camera/CameraTransition.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	float EvaluateCameraBlendCurve(const CameraBlendCurve curve, const float t) noexcept
	{
		const float x{ std::isfinite(t) ? std::clamp(t, 0.0f, 1.0f) : 1.0f };
		switch (curve)
		{
		case CameraBlendCurve::SmoothStep: return x * x * (3.0f - 2.0f * x);
		case CameraBlendCurve::EaseIn:     return x * x;
		case CameraBlendCurve::EaseOut:    return 1.0f - (1.0f - x) * (1.0f - x);
		case CameraBlendCurve::Linear:
		default:                           return x;
		}
	}

	CameraState BlendCameraStates(const CameraState& from, const CameraState& to, const float alpha) noexcept
	{
		const float a{ std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f };
		CameraState out{ to }; // 離散値(投影種別/near/far/由来 Entity)は入側
		out.position = Vector3f::Lerp(from.position, to.position, a);
		out.rotation = Quaternion::Nlerp(from.rotation, to.rotation, a);
		out.fovYRadians = from.fovYRadians + (to.fovYRadians - from.fovYRadians) * a;
		out.orthoHalfHeight = from.orthoHalfHeight + (to.orthoHalfHeight - from.orthoHalfHeight) * a;
		return out;
	}
}
