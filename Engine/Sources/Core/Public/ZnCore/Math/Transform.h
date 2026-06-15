#pragma once

#include <ZnCore/CoreApi.h>
#include "Vector3.h"
#include "Quaternion.h"
#include "Matrix44.h"

namespace zen
{
	struct Transform final
	{
	public:
		Transform() noexcept = default;

		Transform(const Vector3f& location, const Quaternion& rotation, const Vector3f& scale)
			: _rotation{ rotation }
			, _location{ location }
			, _scale{ scale }
		{
		}

		Transform(const Transform& other) noexcept = default;
		Transform& operator=(const Transform& other) noexcept = default;
		Transform(Transform&& other) noexcept = default;
		Transform& operator=(Transform&& other) noexcept = default;
		~Transform() noexcept = default;

		[[nodiscard]] bool operator==(const Transform& other) const noexcept;
		[[nodiscard]] bool operator!=(const Transform& other) const noexcept;

		[[nodiscard]] Vector3f GetLocation() const noexcept;
		[[nodiscard]] Quaternion GetRotation() const noexcept;
		[[nodiscard]] Vector3f GetScale() const noexcept;

		void SetLocation(const Vector3f& location) noexcept;
		void SetRotation(const Quaternion& rotation) noexcept;
		void SetScale(const Vector3f& scale) noexcept;
		[[nodiscard]] Matrix44f ToMatrixWithScale() const;

		ZNCORE_API static const Transform Identity;

	private:
		Quaternion _rotation;
		Vector3f _location;
		Vector3f _scale;
	};

	ZEN_FORCEINLINE bool Transform::operator==(const Transform& other) const noexcept
	{
		return (_rotation == other._rotation && _location == other._location && _scale == other._scale);
	}

	ZEN_FORCEINLINE bool Transform::operator!=(const Transform& other) const noexcept
	{
		return (_rotation != other._rotation || _location != other._location || _scale != other._scale);
	}


	ZEN_FORCEINLINE Vector3f Transform::GetLocation() const noexcept
	{
		return _location;
	}

	ZEN_FORCEINLINE Quaternion Transform::GetRotation() const noexcept
	{
		return _rotation;
	}

	ZEN_FORCEINLINE Vector3f Transform::GetScale() const noexcept
	{
		return _scale;
	}

	ZEN_FORCEINLINE void Transform::SetLocation(const Vector3f& location) noexcept
	{
		_location = location;
	}

	ZEN_FORCEINLINE void Transform::SetRotation(const Quaternion& rotation) noexcept
	{
		_rotation = rotation;
	}

	ZEN_FORCEINLINE void Transform::SetScale(const Vector3f& scale) noexcept
	{
		_scale = scale;
	}

	ZEN_FORCEINLINE Matrix44f Transform::ToMatrixWithScale() const
	{
		return Matrix44f::FromScaleRotationTranslation(_scale, _rotation, _location);
	}
}