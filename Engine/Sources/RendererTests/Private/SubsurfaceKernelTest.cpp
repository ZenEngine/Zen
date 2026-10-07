#include <Lighting/SubsurfaceKernel.h>
#include <gtest/gtest.h>
#include <cmath>
#include <cstdint>
#include <vector>

// 肌 SSS の CPU 側の計算(平均自由行程 → 拡散距離、分離型の 1 次元の核)。GPU を使わない。
// 設計: Docs/Design/SubsurfaceScattering.md §8.6 / §8.9。
namespace zen::test
{
	namespace
	{
		constexpr SubsurfaceRgb kSkin{ 0.012f, 0.0042f, 0.0024f }; // 肌の比率の一例(m。2026-10-07 までの既定値。式の検査なので値は任意)

		/** 核の「中心 + 2 × 片側」の和(チャネルごと)。 */
		[[nodiscard]] double KernelSum(const std::vector<SubsurfaceSeparableTap>& taps, const uint32_t channel)
		{
			double sum{ static_cast<double>(taps[0].weight[channel]) };
			for (size_t i{ 1 }; i < taps.size(); ++i)
			{
				sum += 2.0 * static_cast<double>(taps[i].weight[channel]);
			}
			return sum;
		}

		/** 核の 2 次モーメント(ぼけ幅の目安)。 */
		[[nodiscard]] double KernelSecondMoment(const std::vector<SubsurfaceSeparableTap>& taps, const uint32_t channel)
		{
			double sum{ 0.0 };
			for (size_t i{ 1 }; i < taps.size(); ++i)
			{
				const double x{ static_cast<double>(taps[i].offsetWs) };
				sum += 2.0 * static_cast<double>(taps[i].weight[channel]) * x * x;
			}
			return sum;
		}
	}

	TEST(SubsurfaceKernel, MeanFreePathToDiffusionDistanceFollowsFit)
	{
		// s(A) = 3.5 + 100 (A − 0.33)^4。A = 0.33 で最小(3.5)。
		EXPECT_NEAR(BurleyDiffusionDistanceFromMeanFreePath(0.035f, 0.33f), 0.01f, 1e-6f);
		// A = 0.83: s = 3.5 + 100 × 0.5^4 = 9.75。
		EXPECT_NEAR(BurleyDiffusionDistanceFromMeanFreePath(0.0975f, 0.83f), 0.01f, 1e-6f);
		// 平均自由行程に比例する。
		EXPECT_NEAR(BurleyDiffusionDistanceFromMeanFreePath(0.07f, 0.33f), 0.02f, 1e-6f);
		// 範囲外の入力で壊れない(負の行程は 0、アルベドは 0..1 に丸める)。
		EXPECT_EQ(BurleyDiffusionDistanceFromMeanFreePath(-1.0f, 0.5f), 0.0f);
		EXPECT_FLOAT_EQ(BurleyDiffusionDistanceFromMeanFreePath(1.0f, 2.0f), BurleyDiffusionDistanceFromMeanFreePath(1.0f, 1.0f));
	}

	TEST(SubsurfaceKernel, RadiusInverseCdfMatchesCdf)
	{
		for (const double u : { 0.1, 0.5, 0.9, 0.97 })
		{
			const double r{ SampleBurleyRadiusCpu(0.012, u) };
			EXPECT_NEAR(BurleyRadialCdf(r, 0.012), u, 1e-9) << "u = " << u;
		}
	}

	TEST(SubsurfaceKernel, MarginalIntegratesToOne)
	{
		// 周辺分布の全区間の積分 = 1(片側 0.5)。十分遠く(60 d)まで積分する。
		const double d{ 0.01 };
		EXPECT_NEAR(IntegrateBurleyMarginal(0.0, 60.0 * d, d), 0.5, 2e-4);
		// 区間を分けて足しても同じ(加法性)。
		const double split{ IntegrateBurleyMarginal(0.0, d, d) + IntegrateBurleyMarginal(d, 60.0 * d, d) };
		EXPECT_NEAR(split, 0.5, 4e-4);
	}

	TEST(SubsurfaceKernel, WeightsSumToOnePerChannel)
	{
		for (const uint32_t tapsPerSide : { 5u, 8u })
		{
			const std::vector<SubsurfaceSeparableTap> taps{ BuildSubsurfaceSeparableKernel(kSkin, tapsPerSide, 0.97f) };
			ASSERT_EQ(taps.size(), static_cast<size_t>(tapsPerSide) + 1);
			for (uint32_t channel{ 0 }; channel < 3; ++channel)
			{
				EXPECT_NEAR(KernelSum(taps, channel), 1.0, 1e-5) << "taps " << tapsPerSide << " channel " << channel;
			}
			for (const SubsurfaceSeparableTap& tap : taps)
			{
				for (uint32_t channel{ 0 }; channel < 3; ++channel)
				{
					EXPECT_GE(tap.weight[channel], 0.0f);
				}
			}
		}
	}

	TEST(SubsurfaceKernel, OffsetsAreDenseNearCenterAndEndAtMaxRadius)
	{
		const std::vector<SubsurfaceSeparableTap> taps{ BuildSubsurfaceSeparableKernel(kSkin, 8, 0.97f) };
		EXPECT_EQ(taps[0].offsetWs, 0.0f);
		for (size_t i{ 1 }; i < taps.size(); ++i)
		{
			EXPECT_GT(taps[i].offsetWs, taps[i - 1].offsetWs);
		}
		// 間隔は外へ行くほど広い(位置 = 最大半径 × (i/n)²)。
		EXPECT_LT(taps[1].offsetWs - taps[0].offsetWs, taps[8].offsetWs - taps[7].offsetWs);
		// 最後のタップ = 最も深いチャネルの裾切り半径。
		EXPECT_NEAR(static_cast<double>(taps[8].offsetWs), SampleBurleyRadiusCpu(0.012, 0.97), 1e-7);
	}

	TEST(SubsurfaceKernel, DeeperChannelBlursWider)
	{
		// 肌は赤が最も深く散乱する = 赤の核が最も広い。青は中心に集まる。
		const std::vector<SubsurfaceSeparableTap> taps{ BuildSubsurfaceSeparableKernel(kSkin, 8, 0.97f) };
		EXPECT_GT(KernelSecondMoment(taps, 0), KernelSecondMoment(taps, 1));
		EXPECT_GT(KernelSecondMoment(taps, 1), KernelSecondMoment(taps, 2));
		EXPECT_LT(taps[0].weight[0], taps[0].weight[2]) << "中心の重みは浅いチャネルほど大きい";
	}

	TEST(SubsurfaceKernel, ScalesWithDiffusionDistance)
	{
		// d を 2 倍にすると位置が 2 倍になり、重みは変わらない(形が相似)。
		const SubsurfaceRgb doubled{ kSkin[0] * 2.0f, kSkin[1] * 2.0f, kSkin[2] * 2.0f };
		const std::vector<SubsurfaceSeparableTap> base{ BuildSubsurfaceSeparableKernel(kSkin, 8, 0.97f) };
		const std::vector<SubsurfaceSeparableTap> wide{ BuildSubsurfaceSeparableKernel(doubled, 8, 0.97f) };
		ASSERT_EQ(base.size(), wide.size());
		for (size_t i{ 0 }; i < base.size(); ++i)
		{
			EXPECT_NEAR(wide[i].offsetWs, base[i].offsetWs * 2.0f, 1e-7f);
			for (uint32_t channel{ 0 }; channel < 3; ++channel)
			{
				EXPECT_NEAR(wide[i].weight[channel], base[i].weight[channel], 1e-5f);
			}
		}
	}

	TEST(SubsurfaceKernel, TapCountChangesPositionsNotBlurWidthMuch)
	{
		// タップ数が違えば位置は別物(11 タップの核は 17 タップの核の部分集合ではない)。
		const std::vector<SubsurfaceSeparableTap> five{ BuildSubsurfaceSeparableKernel(kSkin, 5, 0.97f) };
		const std::vector<SubsurfaceSeparableTap> eight{ BuildSubsurfaceSeparableKernel(kSkin, 8, 0.97f) };
		EXPECT_NE(five[1].offsetWs, eight[1].offsetWs);
		EXPECT_FLOAT_EQ(five.back().offsetWs, eight.back().offsetWs) << "裾切りの半径は同じ";
		// ぼけ幅(2 次モーメント)は離散化の違いの範囲で近い。
		for (uint32_t channel{ 0 }; channel < 3; ++channel)
		{
			const double a{ KernelSecondMoment(five, channel) };
			const double b{ KernelSecondMoment(eight, channel) };
			EXPECT_NEAR(a / b, 1.0, 0.25) << "channel " << channel;
		}
	}

	TEST(SubsurfaceKernel, MaxRadiusCutChangesKernel)
	{
		// 裾切りを変えると最大半径が変わる = 核の鍵に含める必要がある。
		const std::vector<SubsurfaceSeparableTap> narrow{ BuildSubsurfaceSeparableKernel(kSkin, 8, 0.9f) };
		const std::vector<SubsurfaceSeparableTap> wide{ BuildSubsurfaceSeparableKernel(kSkin, 8, 0.97f) };
		EXPECT_LT(narrow.back().offsetWs, wide.back().offsetWs);
		for (uint32_t channel{ 0 }; channel < 3; ++channel)
		{
			EXPECT_NEAR(KernelSum(narrow, channel), 1.0, 1e-5);
		}
	}
}
