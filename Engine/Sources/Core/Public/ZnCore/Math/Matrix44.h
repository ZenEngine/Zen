#pragma once

#include <ZnCore/CoreApi.h>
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
		* 行列積。乗算順は数学と同じ((*this) * m)。ベクトル変換では (A*B) * v == A * (B * v)。
		* 列優先表現なので、結果の各列は (*this) で m の対応する列を変換したもの。
		*/
		[[nodiscard]] Matrix44f operator*(const Matrix44f& m) const noexcept;

		/** 列ベクトルを変換する: M·v(列優先なので結果 = Σk column[k] * v[k])。同次点/方向の投影に使う。 */
		[[nodiscard]] Vector4f operator*(const Vector4f& v) const noexcept;
		[[nodiscard]] Matrix44f InverseFast() const noexcept;

		/**
		* 列(メモリ上そのまま)。<c>FromScaleRotationTranslation</c> なら列 0..2 が回転、列 3 が平行移動。
		*/
		[[nodiscard]] Vector4f GetColumn(int32_t columnIndex) const noexcept;

		/**
		* 行(各列から 1 成分ずつ集める)。
		*
		* **列ベクトル規約**(<c>clip = M · v</c>)なので、変換後の第 i 成分は「第 i 行と v の内積」。
		* つまりクリップ空間の x'/y'/z'/w' を取り出したいときは**行**を使う
		* (行ベクトル規約 <c>v · M</c> の文献・コードは同じものを**列**から取るので、そのまま持ち込むと
		* 転置になる。フラスタム平面抽出で踏みやすい罠)。
		*/
		[[nodiscard]] Vector4f GetRow(int32_t rowIndex) const noexcept;

		/** 
		* 右手系で深度がFarが無限大でReverseDepthとなる透視投影行列を作成します。
		* 深度の範囲は[0, 1]です。
		*/
		[[nodiscard]] static Matrix44f PerspectiveInfiniteReverseRh(float fovyRadians, float aspectRatio, float nearPlane);
		/**
		* 右手系・ReverseDepth([0,1]・near=1 / far=0)の正射影行列を作成します(有限 far)。
		* ビュー空間 z ∈ [-near, -far] を深度 [1, 0] へ線形に写します(w=1 のまま=透視除算なし)。
		*/
		[[nodiscard]] static Matrix44f OrthographicReverseRh(float halfWidth, float halfHeight, float nearPlane, float farPlane);
		[[nodiscard]] static Matrix44f FromRotationX(float angleRadians);
		[[nodiscard]] static Matrix44f FromRotationY(float angleRadians);
		[[nodiscard]] static Matrix44f FromRotationZ(float angleRadians);
		[[nodiscard]] static Matrix44f FromScaleRotationTranslation(const Vector3f& scale, const Quaternion& rotation, const Vector3f& translation);

		/** 列から作る(<c>GetColumn(i)</c> が <paramref name="column0"/>.. をそのまま返す)。変換済みの行列を運ぶときに使う。 */
		[[nodiscard]] static Matrix44f FromColumns(const Vector4f& column0, const Vector4f& column1, const Vector4f& column2, const Vector4f& column3) noexcept;

		/** 行から作る(<c>GetRow(i)</c> が <paramref name="row0"/>.. を返す)。数学の表記どおりに並べるときに使う。 */
		[[nodiscard]] static Matrix44f FromRows(const Vector4f& row0, const Vector4f& row1, const Vector4f& row2, const Vector4f& row3) noexcept;

		ZNCORE_API static const Matrix44f Identity;
		ZNCORE_API static const Matrix44f Zero;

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

	inline Vector4f Matrix44f::GetColumn(const int32_t columnIndex) const noexcept
	{
		return Vector4f{ _columns[columnIndex] };
	}

	inline Vector4f Matrix44f::GetRow(const int32_t rowIndex) const noexcept
	{
		// 列優先なので、行は 4 つの列から 1 成分ずつ拾う(転置ではなく成分抽出)。
		const auto element = [rowIndex](const Simd::Simd4f column) noexcept
		{
			switch (rowIndex)
			{
			case 0:  return Simd::GetX(column);
			case 1:  return Simd::GetY(column);
			case 2:  return Simd::GetZ(column);
			default: return Simd::GetW(column);
			}
		};
		return Vector4f{
			element(_columns[0]),
			element(_columns[1]),
			element(_columns[2]),
			element(_columns[3]) };
	}

	inline Matrix44f Matrix44f::operator*(const Matrix44f& m) const noexcept
	{
		// 結果の列 j = (*this) * (m の列 j) = Σk this.column[k] * m[k][j]
		const auto transformColumn = [this](Simd::Simd4f column) noexcept -> Simd::Simd4f
		{
#if defined(ZEN_SIMD_SSE)
			Simd::Simd4f x{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(0, 0, 0, 0)) };
			Simd::Simd4f y{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(1, 1, 1, 1)) };
			Simd::Simd4f z{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(2, 2, 2, 2)) };
			Simd::Simd4f w{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(3, 3, 3, 3)) };
			x = _mm_mul_ps(x, _columns[0]);
			y = _mm_mul_ps(y, _columns[1]);
			z = _mm_mul_ps(z, _columns[2]);
			w = _mm_mul_ps(w, _columns[3]);
			x = _mm_add_ps(x, z);
			y = _mm_add_ps(y, w);
			return _mm_add_ps(x, y);
#else
			const Simd::Simd4f xz{
				Simd::Add(
					Simd::Mul(_columns[0], Simd::SplatX(column)),
					Simd::Mul(_columns[2], Simd::SplatZ(column)))
			};
			const Simd::Simd4f yw{
				Simd::Add(
					Simd::Mul(_columns[1], Simd::SplatY(column)),
					Simd::Mul(_columns[3], Simd::SplatW(column)))
			};
			return Simd::Add(xz, yw);
#endif
		};
		return Matrix44f
		{
			transformColumn(m._columns[0]),
			transformColumn(m._columns[1]),
			transformColumn(m._columns[2]),
			transformColumn(m._columns[3])
		};
	}

	inline Vector4f Matrix44f::operator*(const Vector4f& v) const noexcept
	{
		// 列優先: M·v = Σk column[k] * v[k](operator*(Matrix44f) の transformColumn と同一)。
		const Simd::Simd4f column{ Simd::Set(v.GetX(), v.GetY(), v.GetZ(), v.GetW()) };
#if defined(ZEN_SIMD_SSE)
		Simd::Simd4f x{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(0, 0, 0, 0)) };
		Simd::Simd4f y{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(1, 1, 1, 1)) };
		Simd::Simd4f z{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(2, 2, 2, 2)) };
		Simd::Simd4f w{ _mm_shuffle_ps(column, column, _MM_SHUFFLE(3, 3, 3, 3)) };
		x = _mm_mul_ps(x, _columns[0]);
		y = _mm_mul_ps(y, _columns[1]);
		z = _mm_mul_ps(z, _columns[2]);
		w = _mm_mul_ps(w, _columns[3]);
		x = _mm_add_ps(x, z);
		y = _mm_add_ps(y, w);
		return Vector4f{ _mm_add_ps(x, y) };
#else
		const Simd::Simd4f xz{
			Simd::Add(
				Simd::Mul(_columns[0], Simd::SplatX(column)),
				Simd::Mul(_columns[2], Simd::SplatZ(column)))
		};
		const Simd::Simd4f yw{
			Simd::Add(
				Simd::Mul(_columns[1], Simd::SplatY(column)),
				Simd::Mul(_columns[3], Simd::SplatW(column)))
		};
		return Vector4f{ Simd::Add(xz, yw) };
#endif
	}

	namespace details
	{
#if defined(ZEN_SIMD_SSE)
		template<int X, int Y, int Z, int W>
		ZEN_FORCEINLINE Simd::Simd4f Swizzle(Simd::Simd4f value) noexcept
		{
			return _mm_shuffle_ps(value, value, _MM_SHUFFLE(W, Z, Y, X));
		}

		template<int X, int Y, int Z, int W>
		ZEN_FORCEINLINE Simd::Simd4f Shuffle(Simd::Simd4f first, Simd::Simd4f second) noexcept
		{
			return _mm_shuffle_ps(first, second, _MM_SHUFFLE(W, Z, Y, X));
		}

		ZEN_FORCEINLINE Simd::Simd4f Matrix2Multiply(
			Simd::Simd4f first,
			Simd::Simd4f second) noexcept
		{
			return _mm_add_ps(
				_mm_mul_ps(first, Swizzle<0, 0, 3, 3>(second)),
				_mm_mul_ps(Swizzle<2, 3, 0, 1>(first), Swizzle<1, 1, 2, 2>(second)));
		}

		ZEN_FORCEINLINE Simd::Simd4f Matrix2AdjugateMultiply(
			Simd::Simd4f first,
			Simd::Simd4f second) noexcept
		{
			return _mm_sub_ps(
				_mm_mul_ps(Swizzle<3, 0, 3, 0>(first), second),
				_mm_mul_ps(Swizzle<2, 1, 2, 1>(first), Swizzle<1, 0, 3, 2>(second)));
		}

		ZEN_FORCEINLINE Simd::Simd4f Matrix2MultiplyAdjugate(
			Simd::Simd4f first,
			Simd::Simd4f second) noexcept
		{
			return _mm_sub_ps(
				_mm_mul_ps(first, Swizzle<3, 3, 0, 0>(second)),
				_mm_mul_ps(Swizzle<2, 3, 0, 1>(first), Swizzle<1, 1, 2, 2>(second)));
		}
#endif
	}

	inline Matrix44f Matrix44f::InverseFast() const noexcept
	{
#if defined(ZEN_SIMD_SSE)
		const Simd::Simd4f matrixA{ details::Shuffle<0, 1, 0, 1>(_columns[0], _columns[1]) };
		const Simd::Simd4f matrixC{ details::Shuffle<2, 3, 2, 3>(_columns[0], _columns[1]) };
		const Simd::Simd4f matrixB{ details::Shuffle<0, 1, 0, 1>(_columns[2], _columns[3]) };
		const Simd::Simd4f matrixD{ details::Shuffle<2, 3, 2, 3>(_columns[2], _columns[3]) };

		const Simd::Simd4f subDeterminants{
			_mm_sub_ps(
				_mm_mul_ps(
					details::Shuffle<0, 2, 0, 2>(_columns[0], _columns[2]),
					details::Shuffle<1, 3, 1, 3>(_columns[1], _columns[3])),
				_mm_mul_ps(
					details::Shuffle<1, 3, 1, 3>(_columns[0], _columns[2]),
					details::Shuffle<0, 2, 0, 2>(_columns[1], _columns[3])))
		};
		const Simd::Simd4f determinantA{ details::Swizzle<0, 0, 0, 0>(subDeterminants) };
		const Simd::Simd4f determinantC{ details::Swizzle<1, 1, 1, 1>(subDeterminants) };
		const Simd::Simd4f determinantB{ details::Swizzle<2, 2, 2, 2>(subDeterminants) };
		const Simd::Simd4f determinantD{ details::Swizzle<3, 3, 3, 3>(subDeterminants) };

		const Simd::Simd4f adjugateDMultiplyC{
			details::Matrix2AdjugateMultiply(matrixD, matrixC)
		};
		const Simd::Simd4f adjugateAMultiplyB{
			details::Matrix2AdjugateMultiply(matrixA, matrixB)
		};

		Simd::Simd4f adjugateX{
			_mm_sub_ps(
				_mm_mul_ps(determinantD, matrixA),
				details::Matrix2Multiply(matrixB, adjugateDMultiplyC))
		};
		Simd::Simd4f adjugateW{
			_mm_sub_ps(
				_mm_mul_ps(determinantA, matrixD),
				details::Matrix2Multiply(matrixC, adjugateAMultiplyB))
		};
		Simd::Simd4f adjugateY{
			_mm_sub_ps(
				_mm_mul_ps(determinantB, matrixC),
				details::Matrix2MultiplyAdjugate(matrixD, adjugateAMultiplyB))
		};
		Simd::Simd4f adjugateZ{
			_mm_sub_ps(
				_mm_mul_ps(determinantC, matrixB),
				details::Matrix2MultiplyAdjugate(matrixA, adjugateDMultiplyC))
		};

		Simd::Simd4f determinant{
			_mm_add_ps(
				_mm_mul_ps(determinantA, determinantD),
				_mm_mul_ps(determinantB, determinantC))
		};
		Simd::Simd4f trace{
			_mm_mul_ps(adjugateAMultiplyB, details::Swizzle<0, 2, 1, 3>(adjugateDMultiplyC))
		};
		trace = _mm_hadd_ps(trace, trace);
		trace = _mm_hadd_ps(trace, trace);
		determinant = _mm_sub_ps(determinant, trace);

		const Simd::Simd4f reciprocalDeterminant{
			_mm_div_ps(_mm_setr_ps(1.0f, -1.0f, -1.0f, 1.0f), determinant)
		};
		adjugateX = _mm_mul_ps(adjugateX, reciprocalDeterminant);
		adjugateY = _mm_mul_ps(adjugateY, reciprocalDeterminant);
		adjugateZ = _mm_mul_ps(adjugateZ, reciprocalDeterminant);
		adjugateW = _mm_mul_ps(adjugateW, reciprocalDeterminant);

		return Matrix44f{
			details::Shuffle<3, 1, 3, 1>(adjugateX, adjugateZ),
			details::Shuffle<2, 0, 2, 0>(adjugateX, adjugateZ),
			details::Shuffle<3, 1, 3, 1>(adjugateY, adjugateW),
			details::Shuffle<2, 0, 2, 0>(adjugateY, adjugateW)
		};
#else
		float augmented[4][8]{};
		for (int row = 0; row < 4; ++row)
		{
			augmented[row][0] = row == 0 ? Simd::GetX(_columns[0])
				: row == 1 ? Simd::GetY(_columns[0])
				: row == 2 ? Simd::GetZ(_columns[0]) : Simd::GetW(_columns[0]);
			augmented[row][1] = row == 0 ? Simd::GetX(_columns[1])
				: row == 1 ? Simd::GetY(_columns[1])
				: row == 2 ? Simd::GetZ(_columns[1]) : Simd::GetW(_columns[1]);
			augmented[row][2] = row == 0 ? Simd::GetX(_columns[2])
				: row == 1 ? Simd::GetY(_columns[2])
				: row == 2 ? Simd::GetZ(_columns[2]) : Simd::GetW(_columns[2]);
			augmented[row][3] = row == 0 ? Simd::GetX(_columns[3])
				: row == 1 ? Simd::GetY(_columns[3])
				: row == 2 ? Simd::GetZ(_columns[3]) : Simd::GetW(_columns[3]);
			augmented[row][row + 4] = 1.0f;
		}

		for (int pivotColumn = 0; pivotColumn < 4; ++pivotColumn)
		{
			int pivotRow{ pivotColumn };
			for (int row = pivotColumn + 1; row < 4; ++row)
			{
				if (Math::Abs(augmented[row][pivotColumn]) > Math::Abs(augmented[pivotRow][pivotColumn]))
				{
					pivotRow = row;
				}
			}
			if (pivotRow != pivotColumn)
			{
				for (int column = 0; column < 8; ++column)
				{
					const float temporary{ augmented[pivotColumn][column] };
					augmented[pivotColumn][column] = augmented[pivotRow][column];
					augmented[pivotRow][column] = temporary;
				}
			}

			const float reciprocalPivot{ 1.0f / augmented[pivotColumn][pivotColumn] };
			for (int column = 0; column < 8; ++column)
			{
				augmented[pivotColumn][column] *= reciprocalPivot;
			}
			for (int row = 0; row < 4; ++row)
			{
				if (row == pivotColumn)
				{
					continue;
				}
				const float factor{ augmented[row][pivotColumn] };
				for (int column = 0; column < 8; ++column)
				{
					augmented[row][column] -= factor * augmented[pivotColumn][column];
				}
			}
		}

		return Matrix44f{
			Simd::Set(augmented[0][4], augmented[1][4], augmented[2][4], augmented[3][4]),
			Simd::Set(augmented[0][5], augmented[1][5], augmented[2][5], augmented[3][5]),
			Simd::Set(augmented[0][6], augmented[1][6], augmented[2][6], augmented[3][6]),
			Simd::Set(augmented[0][7], augmented[1][7], augmented[2][7], augmented[3][7])
		};
#endif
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

	inline Matrix44f Matrix44f::OrthographicReverseRh(float halfWidth, float halfHeight, float nearPlane, float farPlane)
	{
		// reverse-Z 線形: z' = (z_view + far) / (far - near)。z_view = -near → 1 / z_view = -far → 0。
		const float invRange = 1.0f / (farPlane - nearPlane);
		return Matrix44f
		{
			Simd::Set(1.0f / halfWidth, 0.0f, 0.0f, 0.0f),
			Simd::Set(0.0f, 1.0f / halfHeight, 0.0f, 0.0f),
			Simd::Set(0.0f, 0.0f, invRange, 0.0f),
			Simd::Set(0.0f, 0.0f, farPlane * invRange, 1.0f)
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

	inline Matrix44f Matrix44f::FromColumns(
		const Vector4f& column0, const Vector4f& column1, const Vector4f& column2, const Vector4f& column3) noexcept
	{
		const auto simd = [](const Vector4f& v) noexcept { return Simd::Set(v.GetX(), v.GetY(), v.GetZ(), v.GetW()); };
		return Matrix44f(simd(column0), simd(column1), simd(column2), simd(column3));
	}

	inline Matrix44f Matrix44f::FromRows(const Vector4f& row0, const Vector4f& row1, const Vector4f& row2, const Vector4f& row3) noexcept
	{
		return Matrix44f(
			Simd::Set(row0.GetX(), row1.GetX(), row2.GetX(), row3.GetX()),
			Simd::Set(row0.GetY(), row1.GetY(), row2.GetY(), row3.GetY()),
			Simd::Set(row0.GetZ(), row1.GetZ(), row2.GetZ(), row3.GetZ()),
			Simd::Set(row0.GetW(), row1.GetW(), row2.GetW(), row3.GetW()));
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
