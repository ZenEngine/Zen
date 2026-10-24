#include <gtest/gtest.h>

#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <DirectXMath.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>

namespace
{
	void ExpectMatrixNearDirectXMath(
		const zen::Matrix44f& actual,
		DirectX::FXMMATRIX expected,
		float tolerance = 2.0e-5f)
	{
		static_assert(sizeof(zen::Matrix44f) == sizeof(float) * 16);
		const auto actualValues = std::bit_cast<std::array<float, 16>>(actual);
		DirectX::XMFLOAT4X4 expectedValues;
		DirectX::XMStoreFloat4x4(&expectedValues, expected);
		const float* expectedData = &expectedValues.m[0][0];

		for (size_t index = 0; index < actualValues.size(); ++index)
		{
			EXPECT_NEAR(actualValues[index], expectedData[index], tolerance) << "index=" << index;
		}
	}

	DirectX::XMMATRIX LoadAsDirectXMatrix(const zen::Matrix44f& matrix)
	{
		const std::array<float, 16> values{
			std::bit_cast<std::array<float, 16>>(matrix)
		};
		return DirectX::XMMATRIX{
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 0)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 4)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 8)),
			DirectX::XMLoadFloat4(reinterpret_cast<const DirectX::XMFLOAT4*>(values.data() + 12))
		};
	}

	zen::Matrix44f MakeMatrix(const std::array<float, 16>& values)
	{
		static_assert(std::is_trivially_copyable_v<zen::Matrix44f>);
		return std::bit_cast<zen::Matrix44f>(values);
	}

	TEST(Matrix44fTest, GetRowGathersAcrossColumnsAndGetColumnIsMemoryOrder)
	{
		// 列優先メモリ: values[column * 4 + row]。
		const zen::Matrix44f matrix{ MakeMatrix({
			 0.0f,  1.0f,  2.0f,  3.0f,   // 列 0
			 4.0f,  5.0f,  6.0f,  7.0f,   // 列 1
			 8.0f,  9.0f, 10.0f, 11.0f,   // 列 2
			12.0f, 13.0f, 14.0f, 15.0f }) }; // 列 3

		// 列はメモリ順そのまま。
		const zen::Vector4f column1{ matrix.GetColumn(1) };
		EXPECT_FLOAT_EQ(column1.GetX(), 4.0f);
		EXPECT_FLOAT_EQ(column1.GetW(), 7.0f);

		// 行は各列から 1 成分ずつ集める(row i の第 j 成分 = values[j * 4 + i])。
		const zen::Vector4f row1{ matrix.GetRow(1) };
		EXPECT_FLOAT_EQ(row1.GetX(), 1.0f);
		EXPECT_FLOAT_EQ(row1.GetY(), 5.0f);
		EXPECT_FLOAT_EQ(row1.GetZ(), 9.0f);
		EXPECT_FLOAT_EQ(row1.GetW(), 13.0f);
	}

	TEST(Matrix44fTest, GetRowIsTheClipSpaceComponent)
	{
		// 列ベクトル規約(clip = M · v)なので、変換後の第 i 成分は「第 i 行と v の内積」。
		// フラスタム平面抽出はこれに依存している(行ベクトル規約の実装をそのまま持ち込むと転置になる)。
		const zen::Matrix44f matrix{ zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ 2.0f, 3.0f, 4.0f },
			zen::Quaternion::Identity,
			zen::Vector3f{ 10.0f, 20.0f, 30.0f }) };

		const zen::Vector3f point{ 1.0f, 1.0f, 1.0f };
		const zen::Vector4f row0{ matrix.GetRow(0) };
		const float x{
			row0.GetX() * point.GetX()
			+ row0.GetY() * point.GetY()
			+ row0.GetZ() * point.GetZ()
			+ row0.GetW() };

		EXPECT_FLOAT_EQ(x, 2.0f * 1.0f + 10.0f); // scale.x * p.x + translation.x
	}

	TEST(Matrix44fTest, IdentityZeroAndFactoriesHaveStableEquality)
	{
		EXPECT_EQ(zen::Matrix44f::Identity, zen::Matrix44f::FromRotationX(0.0f));
		EXPECT_EQ(zen::Matrix44f::Identity, zen::Matrix44f::FromRotationY(0.0f));
		EXPECT_EQ(zen::Matrix44f::Identity, zen::Matrix44f::FromRotationZ(0.0f));
		EXPECT_NE(zen::Matrix44f::Identity, zen::Matrix44f::Zero);
		EXPECT_FALSE(zen::Matrix44f::Identity != zen::Matrix44f::Identity);

		EXPECT_EQ(
			zen::Matrix44f::Identity,
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::Identity,
				zen::Vector3f::Zero));
	}

	TEST(Matrix44fTest, FactoriesReactToEveryInputAndEquivalentRotationsAgree)
	{
		const float angle = 0.63f;
		EXPECT_EQ(
			zen::Matrix44f::FromRotationX(angle),
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::FromRotationX(angle),
				zen::Vector3f::Zero));
		EXPECT_EQ(
			zen::Matrix44f::FromRotationY(angle),
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::FromRotationY(angle),
				zen::Vector3f::Zero));
		EXPECT_EQ(
			zen::Matrix44f::FromRotationZ(angle),
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f::One,
				zen::Quaternion::FromRotationZ(angle),
				zen::Vector3f::Zero));

		const auto perspective = zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1.5f, 0.1f);
		EXPECT_EQ(perspective, perspective);
		EXPECT_NE(perspective, zen::Matrix44f::PerspectiveInfiniteReverseRh(0.9f, 1.5f, 0.1f));
		EXPECT_NE(perspective, zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1.6f, 0.1f));
		EXPECT_NE(perspective, zen::Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1.5f, 0.2f));

		const auto srt = zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f(2.0f, 3.0f, 4.0f),
			zen::Quaternion::FromEulerZXYEx(0.2f, 0.4f, -0.7f),
			zen::Vector3f(5.0f, 6.0f, 7.0f));
		EXPECT_NE(srt, zen::Matrix44f::Identity);
		EXPECT_NE(srt, zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f(2.0f, 3.0f, 4.0f),
			zen::Quaternion::FromEulerZXYEx(0.2f, 0.4f, -0.7f),
			zen::Vector3f(5.0f, 6.0f, 8.0f)));
	}

	TEST(Matrix44fTest, ScaleRotationTranslationMatchesDirectXMath)
	{
		const zen::Vector3f scale{ 2.0f, 3.0f, 4.0f };
		const zen::Quaternion rotation = zen::Quaternion::FromEulerZXYEx(0.2f, -0.4f, 0.7f);
		const zen::Vector3f translation{ 5.0f, -6.0f, 7.0f };
		const DirectX::XMVECTOR directXScale =
			DirectX::XMVectorSet(scale.GetX(), scale.GetY(), scale.GetZ(), 0.0f);
		const DirectX::XMVECTOR directXRotation =
			DirectX::XMVectorSet(rotation.GetX(), rotation.GetY(), rotation.GetZ(), rotation.GetW());
		const DirectX::XMVECTOR directXTranslation =
			DirectX::XMVectorSet(translation.GetX(), translation.GetY(), translation.GetZ(), 0.0f);

		ExpectMatrixNearDirectXMath(
			zen::Matrix44f::FromScaleRotationTranslation(scale, rotation, translation),
			DirectX::XMMatrixAffineTransformation(
				directXScale,
				DirectX::XMVectorZero(),
				directXRotation,
				directXTranslation));
	}

	TEST(Matrix44fTest, MultiplicationMatchesDirectXMathWithColumnVectorConvention)
	{
		const zen::Matrix44f first = zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ 2.0f, -3.0f, 0.75f },
			zen::Quaternion::FromEulerZXYEx(0.4f, -0.7f, 1.1f),
			zen::Vector3f{ 12.0f, -5.0f, 3.0f });
		const zen::Matrix44f second = zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ -1.5f, 0.5f, 4.0f },
			zen::Quaternion::FromEulerZXYEx(-0.2f, 0.9f, -1.4f),
			zen::Vector3f{ -7.0f, 8.0f, 2.0f });

		const DirectX::XMMATRIX directXFirst{ LoadAsDirectXMatrix(first) };
		const DirectX::XMMATRIX directXSecond{ LoadAsDirectXMatrix(second) };

		ExpectMatrixNearDirectXMath(
			first * second,
			DirectX::XMMatrixMultiply(directXSecond, directXFirst),
			3.0e-5f);
	}

	TEST(Matrix44fTest, InverseFastMatchesDirectXMathForCommonMatrices)
	{
		const std::array<zen::Matrix44f, 4> matrices{
			zen::Matrix44f::Identity,
			zen::Matrix44f::FromScaleRotationTranslation(
				zen::Vector3f{ 2.0f, -3.0f, 0.75f },
				zen::Quaternion::FromEulerZXYEx(0.4f, -0.7f, 1.1f),
				zen::Vector3f{ 12.0f, -5.0f, 3.0f }),
			zen::Matrix44f::PerspectiveInfiniteReverseRh(1.1f, 1.7f, 0.05f),
			MakeMatrix({
				4.0f, 0.2f, -0.3f, 0.4f,
				-0.1f, 3.5f, 0.6f, -0.2f,
				0.5f, -0.4f, 2.8f, 0.3f,
				-0.2f, 0.7f, 0.1f, 3.2f
			})
		};

		for (size_t index = 0; index < matrices.size(); ++index)
		{
			const DirectX::XMMATRIX directXMatrix{ LoadAsDirectXMatrix(matrices[index]) };
			const DirectX::XMMATRIX directXInverse{
				DirectX::XMMatrixInverse(nullptr, directXMatrix)
			};
			ExpectMatrixNearDirectXMath(matrices[index].InverseFast(), directXInverse, 3.0e-4f);
		}
	}

	TEST(Matrix44fTest, InverseFastProducesNonFiniteValuesForSingularMatrix)
	{
		const zen::Matrix44f inverse{ zen::Matrix44f::Zero.InverseFast() };
		const std::array<float, 16> values{
			std::bit_cast<std::array<float, 16>>(inverse)
		};

		bool hasNonFiniteValue{ false };
		for (const float value : values)
		{
			hasNonFiniteValue |= !std::isfinite(value);
		}
		EXPECT_TRUE(hasNonFiniteValue);
	}

	// Matrix44f * Vector4f = M·v(列優先の列ベクトル変換)。同次点は平行移動を受け、方向(w=0)は受けない。
	TEST(Matrix44fTest, MultiplyVectorTransformsAsColumnVector)
	{
		const zen::Matrix44f m{ zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ 2.0f, 3.0f, 4.0f },
			zen::Quaternion::FromEulerZXYEx(0.0f, 0.0f, 0.0f), // 恒等回転
			zen::Vector3f{ 5.0f, 6.0f, 7.0f }) };

		// 点(w=1): scale してから translation を加える → (2+5, 3+6, 4+7, 1)。
		const zen::Vector4f point{ m * zen::Vector4f{ 1.0f, 1.0f, 1.0f, 1.0f } };
		EXPECT_FLOAT_EQ(point.GetX(), 7.0f);
		EXPECT_FLOAT_EQ(point.GetY(), 9.0f);
		EXPECT_FLOAT_EQ(point.GetZ(), 11.0f);
		EXPECT_FLOAT_EQ(point.GetW(), 1.0f);

		// 方向(w=0): 平行移動を受けない → scale のみ。
		const zen::Vector4f direction{ m * zen::Vector4f{ 1.0f, 1.0f, 1.0f, 0.0f } };
		EXPECT_FLOAT_EQ(direction.GetX(), 2.0f);
		EXPECT_FLOAT_EQ(direction.GetY(), 3.0f);
		EXPECT_FLOAT_EQ(direction.GetZ(), 4.0f);
		EXPECT_FLOAT_EQ(direction.GetW(), 0.0f);

		// 行列積との整合(結合律): (m * m2) * v == m * (m2 * v)。
		const zen::Matrix44f m2{ zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ -1.0f, 0.5f, 2.0f },
			zen::Quaternion::FromEulerZXYEx(0.3f, -0.6f, 0.9f),
			zen::Vector3f{ 1.0f, -2.0f, 3.0f }) };
		const zen::Vector4f v{ 0.7f, -1.3f, 2.1f, 1.0f };
		const zen::Vector4f lhs{ (m * m2) * v };
		const zen::Vector4f rhs{ m * (m2 * v) };
		EXPECT_NEAR(lhs.GetX(), rhs.GetX(), 1e-4f);
		EXPECT_NEAR(lhs.GetY(), rhs.GetY(), 1e-4f);
		EXPECT_NEAR(lhs.GetZ(), rhs.GetZ(), 1e-4f);
		EXPECT_NEAR(lhs.GetW(), rhs.GetW(), 1e-4f);
	}

	// FromColumns / FromRows: 列(GetColumn)・行(GetRow)がそのまま返り、互いに転置の関係。SRT から取り出した列で作り直すと同じ行列。
	TEST(Matrix44fTest, FromColumnsAndFromRowsRoundTrip)
	{
		const zen::Matrix44f srt{ zen::Matrix44f::FromScaleRotationTranslation(
			zen::Vector3f{ 1.5f, 1.5f, 1.5f },
			zen::Quaternion::FromEulerZXYEx(0.3f, 1.1f, -0.4f),
			zen::Vector3f{ 5.0f, -6.0f, 7.0f }) };
		const zen::Matrix44f fromColumns{ zen::Matrix44f::FromColumns(
			srt.GetColumn(0), srt.GetColumn(1), srt.GetColumn(2), srt.GetColumn(3)) };
		EXPECT_EQ(fromColumns, srt);
		const zen::Matrix44f fromRows{ zen::Matrix44f::FromRows(srt.GetRow(0), srt.GetRow(1), srt.GetRow(2), srt.GetRow(3)) };
		EXPECT_EQ(fromRows, srt);

		const zen::Vector4f a{ 1.0f, 2.0f, 3.0f, 4.0f };
		const zen::Vector4f b{ 5.0f, 6.0f, 7.0f, 8.0f };
		const zen::Vector4f c{ 9.0f, 10.0f, 11.0f, 12.0f };
		const zen::Vector4f d{ 13.0f, 14.0f, 15.0f, 16.0f };
		const zen::Matrix44f columns{ zen::Matrix44f::FromColumns(a, b, c, d) };
		EXPECT_EQ(columns.GetColumn(2), c);
		EXPECT_EQ(columns.GetRow(1), (zen::Vector4f{ 2.0f, 6.0f, 10.0f, 14.0f }));
		EXPECT_EQ(zen::Matrix44f::FromRows(a, b, c, d).GetRow(3), d);
		EXPECT_EQ(zen::Matrix44f::FromRows(a, b, c, d), zen::Matrix44f::FromColumns(
			columns.GetRow(0), columns.GetRow(1), columns.GetRow(2), columns.GetRow(3)));
	}
}
