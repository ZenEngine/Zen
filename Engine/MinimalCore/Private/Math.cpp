#include <ZnMinimalCore/Math/Vector2i.h>
#include <ZnMinimalCore/Math/Vector3.h>
#include <ZnMinimalCore/Math/Vector4.h>
#include <ZnMinimalCore/Math/Quaternion.h>
#include <ZnMinimalCore/Math/Matrix44.h>
#include <ZnMinimalCore/Math/Transform.h>

namespace zen
{
	const Vector2i Vector2i::Zero{ 0.0f, 0.0f };
	const Vector2i Vector2i::One{ 1.0f, 1.0f };

	const Vector3f Vector3f::Zero{ 0.0f, 0.0f, 0.0f };
	const Vector3f Vector3f::One{ 1.0f, 1.0f, 1.0f };
	const Vector3f Vector3f::Forward{ 0.0f, 0.0f, -1.0f };
	const Vector3f Vector3f::Backward{ 0.0f, 0.0f, 1.0f };
	const Vector3f Vector3f::Left{ -1.0f, 0.0f, 0.0f };
	const Vector3f Vector3f::Right{ 1.0f, 0.0f, 0.0f };
	const Vector3f Vector3f::Up{ 0.0f, 1.0f, 0.0f };
	const Vector3f Vector3f::Down{ 0.0f, -1.0f, 0.0f };

	const Quaternion Quaternion::Identity{ 0.0f, 0.0f, 0.0f, 1.0f };

	const Matrix44f Matrix44f::Identity{
			Simd::Set(1.0f, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, 1.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 1.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 1.0f) };

	const Matrix44f Matrix44f::Zero{
			Simd::Set(0.0f, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 0.0f) };

	const Transform Transform::Identity
	{
		Vector3f::Zero,
		Quaternion::Identity,
		Vector3f::One
	};
}