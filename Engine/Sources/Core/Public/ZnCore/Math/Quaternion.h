#pragma once

#include <ZnCore/CoreApi.h>
#include "Vector3.h"
#include <ZnCore/CoreTypes.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/SimdVector.h>
#include <ZnCore/AssertionMacros.h>
#include <cmath>
#include <optional>

namespace zen
{
	struct alignas(ZEN_VECTOR_ALIGNMENT) Quaternion final
	{
	public:
		Quaternion() noexcept = default;
		/**
		* @brief 各要素を初期化するコンストラクタ
		*
		* @param[in] x X成分
		* @param[in] y Y成分
		* @param[in] z Z成分
		* @param[in] w W成分
		*/
		Quaternion(float x, float y, float z, float w) noexcept;
		Quaternion(const Quaternion& other) noexcept = default;
		Quaternion& operator=(const Quaternion& other) noexcept = default;
		Quaternion(Quaternion&& other) noexcept = default;
		Quaternion& operator=(Quaternion&& other) noexcept = default;
		~Quaternion() = default;

		[[nodiscard]] Quaternion operator*(const Quaternion& other) const noexcept;
		[[nodiscard]] bool operator==(const Quaternion& q) const noexcept;
		[[nodiscard]] bool operator!=(const Quaternion& q) const noexcept;


		explicit Quaternion(Forceinit_t) noexcept;

		[[nodiscard]]
		float GetX() const noexcept;

		[[nodiscard]]
		float GetY() const noexcept;

		[[nodiscard]]
		float GetZ() const noexcept;

		[[nodiscard]]
		float GetW() const noexcept;

		[[nodiscard]] Quaternion Conjugated() const noexcept;

		[[nodiscard]] float LengthSquared() const noexcept;
		[[nodiscard]] float Length() const noexcept;

		/**
		* 正規化した四元数。0 除算のチェックを行わない。
		* @pre 長さが 0 より大きい。
		*/
		[[nodiscard]] Quaternion NormalizedUnsafe() const noexcept;

		/**
		* 正規化した四元数。長さがゼロ・非有限(NaN/inf)なら fallback。
		* 失敗時に黙って Identity を返す API は置かない。既定は呼び手が明示する: NormalizedOr(Quaternion::Identity)。
		*/
		[[nodiscard]] Quaternion NormalizedOr(const Quaternion& fallback) const noexcept;

		/** 正規化した四元数。長さがゼロ・非有限なら std::nullopt。 */
		[[nodiscard]] std::optional<Quaternion> TryNormalized() const noexcept;

		/** 長さの二乗が 1 ± tolerance に収まるか(assert・テスト用)。 */
		[[nodiscard]] bool IsNormalized(float tolerance = Math::NormalizedTolerance) const noexcept;

		[[nodiscard]] Vector3f RotateVector(const Vector3f& v) const noexcept;

		[[nodiscard]] Vector3f ToEulerZXYEx() const;

		[[nodiscard]] static Quaternion FromRotationX(float angleRadians);
		[[nodiscard]] static Quaternion FromRotationY(float angleRadians);
		[[nodiscard]] static Quaternion FromRotationZ(float angleRadians);

		/** 外部回転でZ軸、X軸、Y軸の順で回転を行います。 */
		[[nodiscard]] static Quaternion FromEulerZXYEx(float xAngleRadian, float yAngleRadian, float zAngleRadian);
		/**
		* ローカル +Z を forward、+Y を up に寄せる回転(+X = up × forward)。forward は正規化不要。
		* forward がゼロなら単位四元数、up と平行なら up の代わりに +Z(それも平行なら +X)を使う。
		*/
		[[nodiscard]] static Quaternion FromLookRotation(const Vector3f& forward, const Vector3f& up) noexcept;

		/**
		* 単位軸 unitAxis まわりに angleRadians 回す回転(右手系 = 軸の先から見て反時計回りが正)。
		* @pre unitAxis は正規化済み。
		*/
		[[nodiscard]] static Quaternion FromAxisAngle(const Vector3f& unitAxis, float angleRadians) noexcept;

		/**
		* from の向きを to の向きへ重ねる最小回転(最短の弧)。長さは問わない(正規化不要)。
		* 真逆のときは軸が定まらないので、from に垂直な軸(+X との外積、平行なら +Y との外積)まわりの 180 度。
		* @pre from / to はゼロでない有限のベクトルで、長さ(Vector3f::Length = 二乗の平方根)が有限に表せること。
		*/
		[[nodiscard]] static Quaternion FromTo(const Vector3f& from, const Vector3f& to) noexcept;

		/** 回転角(ラジアン。最短側 = [0, π])。正規化済みであること。 */
		[[nodiscard]] float AngleRadians() const noexcept;

		/** 内積(4 成分)。同じ回転を表す q と -q は符号が逆になる(最短経路判定に使う)。 */
		[[nodiscard]] float Dot(const Quaternion& other) const noexcept;

		/**
		* 最短経路の正規化線形補間(nlerp)。dot<0 なら b を反転して短い方の弧を通り、結果を正規化する。
		* alpha=0 で a、alpha=1 で b(の同値)に厳密一致。slerp と違い角速度は一定でないが、
		* カメラのブレンド/アニメのポーズ補間のような短い弧では視認差がなく分岐も無い。
		* 退化(a≈-b で長さ 0)は単位四元数を返す。
		*/
		[[nodiscard]] static Quaternion Nlerp(const Quaternion& a, const Quaternion& b, float alpha) noexcept;

		/**
		* 最短経路の球面線形補間(slerp)。dot<0 なら b を反転して短い方の弧を通り、弧の上を角速度一定で進む
		* (固定ステップの物理の表示補間のように「1 歩の間を等速で回す」用途)。alpha=0 で a、alpha=1 で b(の同値)。
		* 2 つがほぼ同じ向き(|dot| > 0.9995)のときは sin が退化するので Nlerp に落とす(その範囲では差が float の精度以下)。
		* 入力は正規化済みであること。
		*/
		[[nodiscard]] static Quaternion Slerp(const Quaternion& a, const Quaternion& b, float alpha) noexcept;

		ZNCORE_API static const Quaternion Identity;

	private:

		union
		{
			float _values[4];
			struct
			{
				float _x;
				float _y;
				float _z;
				float _w;
			};
			Simd::Simd4f _value;
		};
	};

	ZEN_FORCEINLINE Quaternion::Quaternion(const float x, const float y, const float z, const float w) noexcept
		: _value{ Simd::Set(x, y, z, w) }
	{
	}

	ZEN_FORCEINLINE Quaternion::Quaternion(Forceinit_t) noexcept
		: Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }
	{
	}

	ZEN_FORCEINLINE Quaternion Quaternion::operator*(const Quaternion& other) const noexcept
	{
		return
		{
			(_w * other._x) + (_x * other._w) + (_y * other._z) - (_z * other._y),
			(_w * other._y) - (_x * other._z) + (_y * other._w) + (_z * other._x),
			(_w * other._z) + (_x * other._y) - (_y * other._x) + (_z * other._w),
			(_w * other._w) - (_x * other._x) - (_y * other._y) - (_z * other._z)
		};
	}

	ZEN_FORCEINLINE bool Quaternion::operator==(const Quaternion& q) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareEq(_value, q._value)) == 0x0f);
	}

	ZEN_FORCEINLINE bool Quaternion::operator!=(const Quaternion& q) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareNeq(_value, q._value)) != 0x00);
	}

	ZEN_FORCEINLINE float Quaternion::GetX() const noexcept
	{
		return Simd::GetX(_value);
	}

	ZEN_FORCEINLINE float Quaternion::GetY() const noexcept
	{
		return Simd::GetY(_value);
	}

	ZEN_FORCEINLINE float Quaternion::GetZ() const noexcept
	{
		return Simd::GetZ(_value);
	}

	ZEN_FORCEINLINE float Quaternion::GetW() const noexcept
	{
		return Simd::GetW(_value);
	}

	ZEN_FORCEINLINE Quaternion Quaternion::Conjugated() const noexcept
	{
		return { -_x, -_y, -_z, _w };
	}

	ZEN_FORCEINLINE float Quaternion::LengthSquared() const noexcept
	{
		return Dot(*this);
	}

	ZEN_FORCEINLINE float Quaternion::Length() const noexcept
	{
		return std::sqrt(LengthSquared());
	}

	ZEN_FORCEINLINE Quaternion Quaternion::NormalizedUnsafe() const noexcept
	{
		const float invLength{ 1.0f / Length() };
		ZEN_ASSERT(!Math::IsNearlyZero(invLength));
		return { _x * invLength, _y * invLength, _z * invLength, _w * invLength };
	}

	ZEN_FORCEINLINE std::optional<Quaternion> Quaternion::TryNormalized() const noexcept
	{
		// glam と同じ判定: 1/length が有限かつ正のときだけ成功。長さ 0・NaN は割る前に弾く
		// (0 で割る式を書くと、最適化で定数が伝わったときに MSVC が C4723 を出す)。
		const float length{ Length() };
		if (!(length > 0.0f))
		{
			return std::nullopt;
		}
		const float invLength{ 1.0f / length };
		if (!(std::isfinite(invLength) && invLength > 0.0f))
		{
			return std::nullopt;
		}
		return Quaternion{ _x * invLength, _y * invLength, _z * invLength, _w * invLength };
	}

	ZEN_FORCEINLINE Quaternion Quaternion::NormalizedOr(const Quaternion& fallback) const noexcept
	{
		const std::optional<Quaternion> normalized{ TryNormalized() };
		return normalized.has_value() ? *normalized : fallback;
	}

	ZEN_FORCEINLINE bool Quaternion::IsNormalized(const float tolerance) const noexcept
	{
		return Math::Abs(LengthSquared() - 1.0f) <= tolerance;
	}

	ZEN_FORCEINLINE float Quaternion::Dot(const Quaternion& other) const noexcept
	{
		return _x * other._x + _y * other._y + _z * other._z + _w * other._w;
	}

	ZEN_FORCEINLINE Quaternion Quaternion::Nlerp(const Quaternion& a, const Quaternion& b, const float alpha) noexcept
	{
		const float sign{ a.Dot(b) >= 0.0f ? 1.0f : -1.0f };
		const float x{ a._x + (b._x * sign - a._x) * alpha };
		const float y{ a._y + (b._y * sign - a._y) * alpha };
		const float z{ a._z + (b._z * sign - a._z) * alpha };
		const float w{ a._w + (b._w * sign - a._w) * alpha };
		const float length{ std::sqrt(x * x + y * y + z * z + w * w) };
		if (length < 1e-8f)
		{
			return Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f };
		}
		const float inv{ 1.0f / length };
		return Quaternion{ x * inv, y * inv, z * inv, w * inv };
	}

	ZEN_FORCEINLINE Quaternion Quaternion::Slerp(const Quaternion& a, const Quaternion& b, const float alpha) noexcept
	{
		float cosTheta{ a.Dot(b) };
		const float sign{ cosTheta >= 0.0f ? 1.0f : -1.0f }; // 短い方の弧
		cosTheta *= sign;
		if (cosTheta > 0.9995f)
		{
			return Nlerp(a, b, alpha); // ほぼ同じ向き: sin(theta) が退化する(Nlerp との差は float の精度以下)
		}
		const float theta{ Math::Acos(cosTheta) };
		const float invSin{ 1.0f / Math::Sin(theta) };
		const float wa{ Math::Sin((1.0f - alpha) * theta) * invSin };
		const float wb{ Math::Sin(alpha * theta) * invSin * sign };
		return Quaternion{ a._x * wa + b._x * wb, a._y * wa + b._y * wb, a._z * wa + b._z * wb, a._w * wa + b._w * wb };
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromRotationX(float angleRadians)
	{
		const auto [s, c] { Math::SinCos(angleRadians * 0.5f)};
		return Quaternion(s, 0.0f, 0.0f, c);
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromRotationY(float angleRadians)
	{
		const auto [s, c] { Math::SinCos(angleRadians * 0.5f)};
		return Quaternion(0.0f, s, 0.0f, c);
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromRotationZ(float angleRadians)
	{
		const auto [s, c] { Math::SinCos(angleRadians * 0.5f)};
		return Quaternion(0.0f, 0.0f, s, c);
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromLookRotation(const Vector3f& forward, const Vector3f& up) noexcept
	{
		const float forwardLength{ forward.Length() };
		if (forwardLength < 1.0e-8f)
		{
			return Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f };
		}
		const Vector3f z{ forward / forwardLength };
		Vector3f x{ Vector3f::Cross(up, z) };
		if (x.LengthSquared() < 1.0e-12f)
		{
			// up と forward が平行: 別の参照軸で横方向を決める。
			x = Vector3f::Cross(Math::Abs(z.GetZ()) < 0.999f ? Vector3f{ 0.0f, 0.0f, 1.0f } : Vector3f{ 1.0f, 0.0f, 0.0f }, z);
		}
		x = x / x.Length();
		const Vector3f y{ Vector3f::Cross(z, x) };

		// 列 = 基底ベクトルの回転行列 → 四元数(トレースの大きい成分で割る数値安定版)。
		const float m00{ x.GetX() }, m01{ y.GetX() }, m02{ z.GetX() };
		const float m10{ x.GetY() }, m11{ y.GetY() }, m12{ z.GetY() };
		const float m20{ x.GetZ() }, m21{ y.GetZ() }, m22{ z.GetZ() };
		const float trace{ m00 + m11 + m22 };
		if (trace > 0.0f)
		{
			const float s{ std::sqrt(trace + 1.0f) * 2.0f };
			return Quaternion{ (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
		}
		if (m00 > m11 && m00 > m22)
		{
			const float s{ std::sqrt(1.0f + m00 - m11 - m22) * 2.0f };
			return Quaternion{ 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
		}
		if (m11 > m22)
		{
			const float s{ std::sqrt(1.0f + m11 - m00 - m22) * 2.0f };
			return Quaternion{ (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
		}
		const float s{ std::sqrt(1.0f + m22 - m00 - m11) * 2.0f };
		return Quaternion{ (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromAxisAngle(const Vector3f& unitAxis, const float angleRadians) noexcept
	{
		ZEN_ASSERT(unitAxis.IsNormalized(1.0e-3f));
		const auto [s, c] { Math::SinCos(angleRadians * 0.5f) };
		return Quaternion{ unitAxis.GetX() * s, unitAxis.GetY() * s, unitAxis.GetZ() * s, c };
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromTo(const Vector3f& from, const Vector3f& to) noexcept
	{
		// 先に単位ベクトルへそろえる(長さの積を作らない = 桁の大きい/小さい入力でも溢れず、正規化の前提も満たす)。
		const float fromLength{ from.Length() };
		const float toLength{ to.Length() };
		ZEN_ASSERT(fromLength > 0.0f && toLength > 0.0f && std::isfinite(fromLength) && std::isfinite(toLength));
		const Vector3f f{ from / fromLength };
		const Vector3f t{ to / toLength };
		const float w{ 1.0f + Vector3f::Dot(f, t) };
		if (w < 1.0e-6f)
		{
			// 真逆: from に垂直な任意の軸まわりの 180 度(w = 0)。
			Vector3f axis{ Vector3f::Cross(f, Vector3f{ 1.0f, 0.0f, 0.0f }) };
			if (axis.LengthSquared() < 1.0e-6f)
			{
				axis = Vector3f::Cross(f, Vector3f{ 0.0f, 1.0f, 0.0f });
			}
			axis = axis / axis.Length();
			return Quaternion{ axis.GetX(), axis.GetY(), axis.GetZ(), 0.0f };
		}
		// q = (f × t, 1 + f·t) を正規化 = 角の半分の回転(半角の公式)。長さ² = 2w ≥ 2e-6 なので正規化は安全。
		const Vector3f axis{ Vector3f::Cross(f, t) };
		return Quaternion{ axis.GetX(), axis.GetY(), axis.GetZ(), w }.NormalizedUnsafe();
	}

	ZEN_FORCEINLINE float Quaternion::AngleRadians() const noexcept
	{
		const float w{ Math::Abs(_w) < 1.0f ? Math::Abs(_w) : 1.0f };
		return 2.0f * std::acos(w);
	}

	ZEN_FORCEINLINE Vector3f Quaternion::RotateVector(const Vector3f& v) const noexcept
	{
		const Vector3f q{ _x, _y, _z };
		const Vector3f t{ 2.0f * Vector3f::Cross(q, v) };
		return v + (_w * t) + Vector3f::Cross(q, t);
	}

	ZEN_FORCEINLINE Vector3f Quaternion::ToEulerZXYEx() const
	{
		const float sx = 2.0f * (_x * _w - _y * _z);
		const float ww{ _w * _w };

		if (Math::Abs(sx) < 0.99999f)
		{
			return {
				Math::Asin(sx),
				Math::Atan2(2.0f * (_x * _z + _y * _w), 2.0f * (ww + _z * _z) - 1.0f),
				Math::Atan2(2.0f * (_x * _y + _z * _w), 2.0f * (ww + _y * _y) - 1.0f)
			};
		}
		else
		{
			return {
				Math::Asin(sx),
				Math::Atan2(2.0f * (_y * _w  - _x * _z), 2.0f * (ww + _x * _x) - 1.0f),
				0.0f
			};
		}
	}

	ZEN_FORCEINLINE Quaternion Quaternion::FromEulerZXYEx(float xAngleRadian, float yAngleRadian, float zAngleRadian)
	{
		// https://qiita.com/aa_debdeb/items/3d02e28fb9ebfa357eaf#%E5%9B%9E%E8%BB%A2%E9%A0%86xzy-2
		const auto [sx, cx] { Math::SinCos(xAngleRadian * 0.5f) };
		const auto [sy, cy] { Math::SinCos(yAngleRadian * 0.5f) };
		const auto [sz, cz] { Math::SinCos(zAngleRadian * 0.5f) };

		return Quaternion
		{
			cx * sy * sz + sx * cy * cz,
			cx * sy * cz - sx * cy * sz,
			cx * cy * sz - sx * sy * cz,
			sx * sy * sz + cx * cy * cz
		};
	}
}