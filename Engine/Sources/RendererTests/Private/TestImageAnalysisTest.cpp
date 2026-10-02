#include <gtest/gtest.h>
#include "TestImageAnalysis.h"

#include <cstdint>
#include <limits>
#include <vector>

// 検出器(TestImageAnalysis.h)そのものの検出力。既知の穴・突出・輪郭・段・折れ・逆転・揺れ・NaN を入れて、数えるべきものを数え、
// 数えてはいけないもの(正常な輪郭・滑らかな傾斜)を数えないこと。検出器が常に 0 を返すように壊れると、それを使う GPU テストは
// 全部「異常なし」で通ってしまう = ここで止める。
namespace zen::test
{
	namespace
	{
		constexpr float kNaN{ std::numeric_limits<float>::quiet_NaN() };
		constexpr float kInf{ std::numeric_limits<float>::infinity() };

		/** 横方向の滑らかな傾斜(0.2 〜 0.8)。 */
		[[nodiscard]] std::vector<float> MakeGradient(const uint32_t width, const uint32_t height)
		{
			std::vector<float> image(static_cast<size_t>(width) * height);
			for (uint32_t y = 0; y < height; ++y)
			{
				for (uint32_t x = 0; x < width; ++x)
				{
					image[static_cast<size_t>(y) * width + x] = 0.2f + 0.6f * static_cast<float>(x) / static_cast<float>(width - 1);
				}
			}
			return image;
		}
	}

	TEST(TestImageAnalysis, CountsNonFiniteAndNegative)
	{
		const float values[]{ 0.0f, 1.0f, kNaN, -kInf, kInf, -0.5f, -1.0e-7f };
		EXPECT_EQ(CountNonFinite(values, std::size(values)), 3u);
		EXPECT_EQ(CountNegative(values, std::size(values)), 3u);           // -inf / -0.5 / -1e-7
		EXPECT_EQ(CountNegative(values, std::size(values), 1.0e-6f), 2u);  // 許容内の微小な負は数えない
	}

	TEST(TestImageAnalysis, IsolatedOutliersFindHolesSpikesAndNaNButNotEdges)
	{
		constexpr uint32_t kW{ 16 };
		constexpr uint32_t kH{ 16 };
		const std::vector<float> smooth{ MakeGradient(kW, kH) };
		EXPECT_EQ(CountIsolatedOutliers(smooth.data(), kW, kH, 0.05f, 0.1f), 0u) << "滑らかな傾斜に外れ値は無い";

		std::vector<float> hole{ smooth };
		hole[5 * kW + 7] = 0.0f; // 穴(欠け)
		EXPECT_EQ(CountIsolatedOutliers(hole.data(), kW, kH, 0.05f, 0.1f), 1u) << "1 画素の穴";

		std::vector<float> spike{ smooth };
		spike[9 * kW + 3] = 10.0f; // ホタル
		EXPECT_EQ(CountIsolatedOutliers(spike.data(), kW, kH, 0.05f, 0.1f), 1u) << "1 画素の突出";

		std::vector<float> nan{ smooth };
		nan[8 * kW + 8] = kNaN;
		EXPECT_EQ(CountIsolatedOutliers(nan.data(), kW, kH, 0.05f, 0.1f), 1u) << "NaN の画素は数え、その近傍は数えない";

		std::vector<float> edge(static_cast<size_t>(kW) * kH);
		for (uint32_t y = 0; y < kH; ++y)
		{
			for (uint32_t x = 0; x < kW; ++x)
			{
				edge[static_cast<size_t>(y) * kW + x] = x < kW / 2 ? 0.0f : 1.0f; // 正常な輪郭(縦の段差)
			}
		}
		EXPECT_EQ(CountIsolatedOutliers(edge.data(), kW, kH, 0.05f, 0.1f), 0u) << "輪郭は外れ値ではない";
	}

	TEST(TestImageAnalysis, ScanlineFindsStepsKinksReversalsAndNaN)
	{
		std::vector<float> ramp{};
		for (uint32_t i = 0; i <= 100; ++i) { ramp.push_back(1.0f - 0.01f * static_cast<float>(i)); }
		const ScanlineSmoothness linear{ MeasureScanline(ramp, -1, 1.0e-5f) };
		EXPECT_NEAR(linear.maxStep, 0.01f, 1.0e-5f);
		EXPECT_LT(linear.maxKink, 1.0e-5f) << "直線に折れは無い";
		EXPECT_EQ(linear.reversals, 0u);
		EXPECT_EQ(linear.nonFinite, 0u);

		std::vector<float> kinked{};
		for (uint32_t i = 0; i <= 100; ++i) { kinked.push_back(i < 50 ? 1.0f : 1.0f - 0.01f * static_cast<float>(i - 50)); }
		const ScanlineSmoothness kink{ MeasureScanline(kinked, -1, 1.0e-5f) };
		EXPECT_NEAR(kink.maxKink, 0.01f, 1.0e-5f) << "平坦 → 傾斜の折れ = 1 歩ぶん";

		std::vector<float> stepped{ ramp };
		for (size_t i = 60; i < stepped.size(); ++i) { stepped[i] -= 0.2f; }
		EXPECT_NEAR(MeasureScanline(stepped, -1, 1.0e-5f).maxStep, 0.21f, 1.0e-4f) << "段(C0 の不連続)";

		std::vector<float> bumped{ ramp };
		bumped[30] += 0.05f;
		EXPECT_EQ(MeasureScanline(bumped, -1, 1.0e-5f).reversals, 1u) << "減少列の中の逆転";

		std::vector<float> withNaN{ ramp };
		withNaN[40] = kNaN;
		EXPECT_EQ(MeasureScanline(withNaN, -1, 1.0e-5f).nonFinite, 1u) << "途中の NaN を数える(max/比較で黙って落とさない)";
	}

	TEST(TestImageAnalysis, TemporalRangeFindsFlickerAndNaN)
	{
		const std::vector<std::vector<float>> steady{ { 0.5f, 0.2f }, { 0.5f, 0.2f }, { 0.5f, 0.2f } };
		EXPECT_EQ(MaxTemporalRange(steady), 0.0f);
		const std::vector<std::vector<float>> flicker{ { 0.5f, 0.2f }, { 0.5f, 0.5f }, { 0.5f, 0.2f } };
		EXPECT_NEAR(MaxTemporalRange(flicker), 0.3f, 1.0e-6f);
		const std::vector<std::vector<float>> withNaN{ { 1.0f }, { kNaN } };
		EXPECT_EQ(MaxTemporalRange(withNaN), kInf) << "NaN を「揺れなし」と取り違えない";
	}
}
