#include <ZnCore/Windows/WindowsInstant.h>
#include <ZnCore/Windows/WindowsProcess.h>
#include <gtest/gtest.h>

#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnCore/Duration.h>

#include <cstdint>

namespace
{
	// ティック→ナノ秒変換の丸めや、計測中の実時間経過を吸収するための許容誤差(2ms)。
	constexpr uint64_t ToleranceNanos{ 2'000'000 };

	[[nodiscard]] uint64_t AbsDiff(uint64_t a, uint64_t b) noexcept
	{
		return a > b ? a - b : b - a;
	}
}

// Now()は単調増加する(後に取った計測値が前の値以上)。
TEST(PlatformInstantTest, NowIsMonotonic)
{
	zen::PlatformInstant previous{ zen::PlatformInstant::Now() };
	for (int i = 0; i < 1000; ++i)
	{
		const zen::PlatformInstant current{ zen::PlatformInstant::Now() };
		EXPECT_FALSE(current < previous);
		previous = current;
	}
}

// 既知のDurationだけ進めたInstantとの差分は、そのDurationにほぼ一致する。
// 実時間に依存しないので決定的に検証できる。
TEST(PlatformInstantTest, DurationSinceMatchesAddedDuration)
{
	const zen::PlatformInstant base{ zen::PlatformInstant::Now() };

	for (const double seconds : { 0.25, 1.0, 1.5, 3.0 })
	{
		const zen::Duration added{ zen::Duration::FromSeconds(seconds) };
		const zen::PlatformInstant later{ base + added };

		const zen::Duration measured{ later.DurationSince(base) };
		EXPECT_LE(AbsDiff(measured.AsNanoSeconds(), added.AsNanoSeconds()), ToleranceNanos)
			<< "seconds=" << seconds;
	}
}

// earlierがlaterより後ろの場合、DurationSinceは負にならず0へ飽和する。
TEST(PlatformInstantTest, DurationSinceClampsToZeroWhenEarlierIsLater)
{
	const zen::PlatformInstant base{ zen::PlatformInstant::Now() };
	const zen::PlatformInstant later{ base + zen::Duration::FromSeconds(1.0) };

	// 引数の方が新しい → 0へ飽和。
	const zen::Duration clamped{ base.DurationSince(later) };
	EXPECT_EQ(clamped.AsNanoSeconds(), 0u);
}

// Durationを足したInstantは元より厳密に後ろになり、比較演算子が整合する。
TEST(PlatformInstantTest, AddDurationOrdersAfter)
{
	const zen::PlatformInstant base{ zen::PlatformInstant::Now() };
	const zen::PlatformInstant later{ base + zen::Duration::FromSeconds(0.5) };

	EXPECT_TRUE(base < later);
	EXPECT_FALSE(later < base);
	EXPECT_TRUE(base == base);
}

// 実際にスリープした分だけElapsedが進む(実時間に対する健全性チェック)。
TEST(PlatformInstantTest, ElapsedReflectsRealSleep)
{
	const zen::PlatformInstant start{ zen::PlatformInstant::Now() };
	zen::PlatformProcess::Sleep(zen::Duration::FromSeconds(0.01));

	const zen::Duration elapsed{ start.Elapsed() };
	// スリープ精度のブレを考慮し、下限のみ厳しめに、上限はゆるく確認する。
	EXPECT_GE(elapsed.AsNanoSeconds(), 5'000'000u);   // 最低5ms
	EXPECT_LT(elapsed.AsNanoSeconds(), 5'000'000'000u); // 5秒未満(無限待ち回帰検知)
	EXPECT_GT(start.ElapsedAsSeconds(), 0.0);
}
