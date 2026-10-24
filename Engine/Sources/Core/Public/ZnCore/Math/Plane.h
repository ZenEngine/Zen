#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Math/MathUtility.h>
#include "Vector3.h"
#include "Vector4.h"

namespace zen
{
	/**
	* 平面 `dot(n, p) + d = 0`(係数 (nx, ny, nz, d))。
	*
	* <b>向きの意味は持ち主が決める</b> —— <see cref="SignedDistance"/> が正なら「法線側」というだけ。
	* フラスタムカリングのように「法線を内向きに揃えて、全平面で距離 >= 0 なら内側」と使うのは、
	* 呼び出し側の規約(この型は判断しない)。
	*
	* <b>単位化は明示的</b>: 符号付き距離が本当の距離になるのは法線が単位のときだけなので、
	* 半径テスト(球/AABB)をするなら <see cref="TryNormalize"/> を通すこと。
	* 退化(法線長 0)を「どう扱うか」も持ち主の都合(例: reverse-Z の無限遠 far は「常に内側」へ落とす)
	* なので、この型は false を返すだけで値を書き換えない。
	*/
	struct alignas(ZEN_VECTOR_ALIGNMENT) Plane final
	{
	public:
		Plane() noexcept = default;

		Plane(const float nx, const float ny, const float nz, const float d) noexcept
			: _coefficients{ nx, ny, nz, d }
		{
		}

		Plane(const Vector3f& normal, const float distance) noexcept
			: _coefficients{ normal.GetX(), normal.GetY(), normal.GetZ(), distance }
		{
		}

		/** 係数ベクトル (nx, ny, nz, d) から作る(クリップ行列の行の和差など)。 */
		explicit Plane(const Vector4f& coefficients) noexcept
			: _coefficients{ coefficients }
		{
		}

		[[nodiscard]] Vector3f GetNormal() const noexcept
		{
			return Vector3f{ _coefficients.GetX(), _coefficients.GetY(), _coefficients.GetZ() };
		}

		/** 原点からの符号付きオフセット d(平面の式 `dot(n,p) + d = 0` の d)。 */
		[[nodiscard]] float GetDistance() const noexcept { return _coefficients.GetW(); }

		[[nodiscard]] Vector4f GetCoefficients() const noexcept { return _coefficients; }

		/**
		* 点の符号付き距離 `dot(n, p) + d`。正 = 法線側。
		* **単位化済みのときだけ**「距離」として意味を持つ(そうでなければ符号だけが正しい)。
		*/
		[[nodiscard]] float SignedDistance(const Vector3f& point) const noexcept
		{
			return _coefficients.GetX() * point.GetX()
				+ _coefficients.GetY() * point.GetY()
				+ _coefficients.GetZ() * point.GetZ()
				+ _coefficients.GetW();
		}

		/**
		* 法線を単位長に正規化する(d も同じ係数で割る)。
		* 法線が退化(長さ ~0)していれば **false を返し、値は変更しない** ── 縮退の扱いは持ち主が決める。
		*/
		[[nodiscard]] bool TryNormalize() noexcept
		{
			const float x{ _coefficients.GetX() };
			const float y{ _coefficients.GetY() };
			const float z{ _coefficients.GetZ() };
			const float length{ Math::Sqrt(x * x + y * y + z * z) };
			if (length < 1e-8f)
			{
				return false;
			}
			const float inverse{ 1.0f / length };
			_coefficients = Vector4f{
				x * inverse,
				y * inverse,
				z * inverse,
				_coefficients.GetW() * inverse };
			return true;
		}

		/** 連続した 4 float へ書き出す(GPU 定数バッファ等の受け渡し)。 */
		void Store(float out[4]) const noexcept { _coefficients.Store(out); }

	private:
		Vector4f _coefficients{};
	};
}
