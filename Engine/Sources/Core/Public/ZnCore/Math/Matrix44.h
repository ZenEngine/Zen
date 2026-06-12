#pragma once
#include "Vector4.h"
#include "Quaternion.h"
#include "Vector3.h"

namespace zen
{
	/**
	* 列優先メモリレイアウトで列優先表現の４行４列行列。
	* 乗算順は数学と同じ順になります。
	*/
	struct alignas(ZEN_VECTOR_ALIGNMENT) Matrix44f final
	{
	public:
		Matrix44f() = default;

		[[nodiscard]] bool operator==(const Matrix44f& m) const noexcept;
		[[nodiscard]] bool operator!=(const Matrix44f& m) const noexcept;

		/** 
		* 右手系で深度がFarが無限大でReverseDepthとなる透視投影行列を作成します。
		* 深度の範囲は[0, 1]です。
		*/
		[[nodiscard]] static Matrix44f PerspectiveInfiniteReverseRh(float fovyRadians, float aspectRatio, float nearPlane);
		[[nodiscard]] static Matrix44f FromRotationX(float angleRadians);
		[[nodiscard]] static Matrix44f FromRotationY(float angleRadians);
		[[nodiscard]] static Matrix44f FromRotationZ(float angleRadians);
		[[nodiscard]] static Matrix44f FromScaleRotationTranslation(const Vector3f& scale, const Quaternion& rotation, const Vector3f& translation);

		/*ZCORE_API*/ static const Matrix44f Identity;
		/*ZCORE_API*/ static const Matrix44f Zero;

	private:
		Matrix44f(Simd::Simd4f column0, Simd::Simd4f column1, Simd::Simd4f column2, Simd::Simd4f column3)
		{
			_columns[0] = column0;
			_columns[1] = column1;
			_columns[2] = column2;
			_columns[3] = column3;
		}

		Simd::Simd4f _columns[4];
	};

	inline bool Matrix44f::operator==(const Matrix44f& m) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareEq(_columns[0], m._columns[0])) == 0x0f) &&
			(Simd::Bitmask(Simd::CompareEq(_columns[1], m._columns[1])) == 0x0f)&&
			(Simd::Bitmask(Simd::CompareEq(_columns[2], m._columns[2])) == 0x0f)&&
			(Simd::Bitmask(Simd::CompareEq(_columns[3], m._columns[3])) == 0x0f);
	}

	inline bool Matrix44f::operator!=(const Matrix44f& m) const noexcept
	{
		return !(*this == m);
	}

	inline Matrix44f Matrix44f::PerspectiveInfiniteReverseRh(float fovyRadians, float aspectRatio, float nearPlane)
	{
		const float f = 1.0f / Math::Tan(0.5f * fovyRadians);
		return Matrix44f
		{
			Simd::Set(f / aspectRatio, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, f, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, -1.0f),
			Simd::Set(0.0f, 0.0f, nearPlane, 0.0f)
		};
	}

	inline Matrix44f Matrix44f::FromRotationX(float angleRadians)
	{
		const auto [s, c] { Math::SinCos(angleRadians)};
		return Matrix44f(
			Simd::Set(1.0f, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, c, s, 0.0f),
			Simd::Set(0.0f, -s, c, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 1.0f));
	}

	inline Matrix44f Matrix44f::FromRotationY(float angleRadians)
	{
		const auto [s, c] { Math::SinCos(angleRadians)};
		return Matrix44f(
			Simd::Set(c, 0.0f, -s, 0.0f),
			Simd::Set(0.0f, 1.0f, 0.0f, 0.0f),
			Simd::Set(s, 0.0f, c, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 1.0f));
	}

	inline Matrix44f Matrix44f::FromRotationZ(float angleRadians)
	{
		const auto [s, c] { Math::SinCos(angleRadians)};
		return Matrix44f(
			Simd::Set(c, s, 0.0f, 0.0f),
			Simd::Set(-s, c, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 1.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, 0.0f, 1.0f));
	}

	namespace details
	{
		struct MatrixColumns43f
		{
			Simd::Simd4f column0;
			Simd::Simd4f column1;
			Simd::Simd4f column2;
		};

		inline MatrixColumns43f QuaternionToVectors(const Quaternion& rotation)
		{
			// Based on JoltPhysics
			// https://github.com/jrouwe/JoltPhysics
			float x = rotation.GetX();
			float y = rotation.GetY();
			float z = rotation.GetZ();
			float w = rotation.GetW();

			float tx = x + x;
			float ty = y + y;
			float tz = z + z;

			float xx = tx * x;
			float yy = ty * y;
			float zz = tz * z;
			float xy = tx * y;
			float xz = tx * z;
			float xw = tx * w;
			float yz = ty * z;
			float yw = ty * w;
			float zw = tz * w;

			MatrixColumns43f result;

			result.column0 = Simd::Set((1.0f - yy) - zz, xy + zw, xz - yw, 0.0f);
			result.column1 = Simd::Set(xy - zw, (1.0f - zz) - xx, yz + xw, 0.0f);
			result.column2 = Simd::Set(xz + yw, yz - xw, (1.0f - xx) - yy, 0.0f);

			return result;
		}
	}

	inline Matrix44f Matrix44f::FromScaleRotationTranslation(const Vector3f& scale, const Quaternion& rotation, const Vector3f& translation)
	{
		const auto [column0, column1, column2] { details::QuaternionToVectors(rotation)};
		return Matrix44f(
			Simd::Mul(column0, scale.GetX()),
			Simd::Mul(column1, scale.GetY()),
			Simd::Mul(column2, scale.GetZ()),
			Simd::Set(translation.GetX(), translation.GetY(), translation.GetZ(), 1.0f));
	}
}