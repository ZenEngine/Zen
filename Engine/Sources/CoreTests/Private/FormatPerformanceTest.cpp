#include <ZnCore/Windows/WindowsPlatform.h>
#include <gtest/gtest.h>

#include <ZnCore/Hal/Platform.h>
#include <ZnCore/Strings/Format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <ratio>

namespace
{
	constexpr size_t IterationCount{ 500000 };
	constexpr size_t BenchmarkRounds{ 7 };
	constexpr double MaximumAllowedSlowdown{ 2.5 };

	template<typename Function>
	double MeasureMedianMilliseconds(Function&& function, uint64_t& checksum)
	{
		std::array<double, BenchmarkRounds> timings{};
		checksum += function();
		for (double& timing : timings)
		{
			const auto start{ std::chrono::steady_clock::now() };
			checksum += function();
			const auto end{ std::chrono::steady_clock::now() };
			timing = std::chrono::duration<double, std::milli>(end - start).count();
		}
		std::sort(timings.begin(), timings.end());
		return timings[BenchmarkRounds / 2];
	}

	ZEN_NOINLINE uint64_t RunZenFormat()
	{
		uint64_t checksum{ 0 };
		for (size_t index{ 0 }; index < IterationCount; ++index)
		{
			const auto result{ zen::FormatStructured<128, 4>(
				u8"Object {Id:08X} at ({X:.2f}, {Y:.2f})",
				static_cast<uint32_t>(index),
				static_cast<double>(index) * 0.25,
				static_cast<double>(index) * -0.5) };
			checksum += result.ToView().Len();
			checksum += result.GetField(0).value.Len();
		}
		return checksum;
	}

	ZEN_NOINLINE uint64_t RunSnprintf()
	{
		uint64_t checksum{ 0 };
		for (size_t index{ 0 }; index < IterationCount; ++index)
		{
			char buffer[128]{};
			const int length{ std::snprintf(
				buffer,
				sizeof(buffer),
				"Object %08X at (%.2f, %.2f)",
				static_cast<unsigned>(index),
				static_cast<double>(index) * 0.25,
				static_cast<double>(index) * -0.5) };
			checksum += static_cast<uint64_t>(length);
			checksum += 8;
		}
		return checksum;
	}

	TEST(FormatPerformanceTest, NamedFormattingHasNoMajorRegressionAgainstSnprintf)
	{
#if !defined(ZEN_BUILD_PROFILE) && !defined(ZEN_BUILD_RETAIL)
		GTEST_SKIP() << "Performance comparison requires an optimized Profile or Retail build.";
#else
		uint64_t zenChecksum{ 0 };
		uint64_t snprintfChecksum{ 0 };
		const double zenMilliseconds{
			MeasureMedianMilliseconds(&RunZenFormat, zenChecksum) };
		const double snprintfMilliseconds{
			MeasureMedianMilliseconds(&RunSnprintf, snprintfChecksum) };

		ASSERT_NE(zenChecksum, 0u);
		ASSERT_NE(snprintfChecksum, 0u);
		ASSERT_GT(snprintfMilliseconds, 0.0);

		const double ratio{ zenMilliseconds / snprintfMilliseconds };
		std::printf(
			"Format: Zen=%.3f ms, snprintf=%.3f ms, ratio=%.3fx\n",
			zenMilliseconds,
			snprintfMilliseconds,
			ratio);
		EXPECT_LE(ratio, MaximumAllowedSlowdown)
			<< "Zen=" << zenMilliseconds
			<< " ms, snprintf=" << snprintfMilliseconds
			<< " ms, ratio=" << ratio << "x";
#endif
	}
}
