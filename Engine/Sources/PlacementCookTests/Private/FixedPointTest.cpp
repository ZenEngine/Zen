#include <ZnPlacementCook/FixedPoint.h>
#include <cmath>
#include <gtest/gtest.h>

// Q16.16 固定小数(決定経路の土台)。近似関数の誤差上限と丸め規則を固定する。
namespace
{
	using namespace zen;
	constexpr float kOne{ 65536.0f };
	[[nodiscard]] Fixed F(const float v) noexcept { return static_cast<Fixed>(std::lround(v * kOne)); }
	[[nodiscard]] float FF(const Fixed v) noexcept { return static_cast<float>(v) / kOne; }
}

TEST(FixedPoint, BasicArithmetic)
{
	EXPECT_EQ(FixedMul(F(1.5f), F(2.0f)), F(3.0f));
	EXPECT_EQ(FixedDiv(F(3.0f), F(2.0f)), F(1.5f));
	EXPECT_EQ(FixedFloor(F(2.75f)), 2);
	EXPECT_EQ(FixedFloor(F(-0.25f)), -1);
	EXPECT_EQ(FixedRound(F(2.5f)), 3);
	EXPECT_EQ(FixedLerp(F(1.0f), F(3.0f), F(0.25f)), F(1.5f));
	EXPECT_EQ(FixedSaturate(F(-1.0f)), 0);
	EXPECT_EQ(FixedSaturate(F(2.0f)), kFixedOne);
	EXPECT_EQ(FixedDiv(kFixedOne, 0), kFixedMax);
	EXPECT_NEAR(FF(FixedSqrt(F(9.0f))), 3.0f, 1e-3f);
	EXPECT_NEAR(FF(FixedSqrt(F(2.0f))), 1.41421f, 1e-3f);
	EXPECT_EQ(FixedSmoothstep(F(0.5f)), F(0.5f));
	EXPECT_EQ(FixedInverseLerp(F(5.0f), F(0.0f), F(10.0f)), F(0.5f));
}

TEST(FixedPoint, TrigApproximationsAreClose)
{
	for (int i = -720; i <= 720; i += 7)
	{
		const float rad{ static_cast<float>(i) * 3.14159265f / 180.0f };
		EXPECT_NEAR(FF(FixedSin(F(rad))), std::sin(rad), 2.5e-3f) << i;
		EXPECT_NEAR(FF(FixedCos(F(rad))), std::cos(rad), 2.5e-3f) << i;
	}
	for (int i = 0; i < 360; i += 5)
	{
		const float rad{ static_cast<float>(i) * 3.14159265f / 180.0f };
		const float x{ std::cos(rad) * 3.0f }, y{ std::sin(rad) * 3.0f };
		float expected{ std::atan2(y, x) };
		float got{ FF(FixedAtan2(F(y), F(x))) };
		float diff{ std::fabs(expected - got) };
		if (diff > 3.14159f) diff = 6.28318f - diff;
		EXPECT_LT(diff, 6e-3f) << i;
	}
	EXPECT_EQ(FixedAtan2(0, 0), 0);
}

TEST(FixedPoint, HalfConversionTruncatesTowardZero)
{
	EXPECT_EQ(FixedToHalfBits(0), 0u);
	EXPECT_EQ(FixedToHalfBits(kFixedOne), 0x3C00u);
	EXPECT_EQ(FixedToHalfBits(F(2.0f)), 0x4000u);
	EXPECT_EQ(FixedToHalfBits(F(-1.0f)), 0xBC00u);
	EXPECT_EQ(FixedToHalfBits(F(0.5f)), 0x3800u);
	// 1.0009765625 = 1 + 1/1024 → 仮数 1
	EXPECT_EQ(FixedToHalfBits(kFixedOne + 64), 0x3C01u);
	// 1 + 1.5/1024 → 切り捨てで仮数 1(偶数丸めなら 2 になり得る)
	EXPECT_EQ(FixedToHalfBits(kFixedOne + 96), 0x3C01u);
	EXPECT_EQ(FixedToHalfBits(F(1.2f)) & 0xFC00u, 0x3C00u);
	EXPECT_EQ(FixedToHalfBits(kFixedMax) & 0xFC00u, 0x7400u); // 32768 弱 = 2^14 段(指数 14 + 15 = 29)
	// 非正規化: 2^-24 単位(Q16.16 の 1 LSB = 2^-16 = 256 × 2^-24)
	EXPECT_EQ(FixedToHalfBits(1), 0x0100u);
}

TEST(FixedPoint, NormConversions)
{
	EXPECT_EQ(FixedToU16Norm(kFixedOne), 65535u);
	EXPECT_EQ(FixedToU16Norm(0), 0u);
	EXPECT_EQ(FixedToU16Norm(F(0.5f)), 32768u);
	EXPECT_EQ(FixedFromU16Norm(65535), kFixedOne);
	EXPECT_EQ(FixedFromU8Norm(255), kFixedOne);
	EXPECT_EQ(FixedFromU8Norm(0), 0);
}
