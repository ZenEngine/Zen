#include <ZnRenderer/VideoMemoryRenderScaleLimit.h>
#include <gtest/gtest.h>

namespace zen::test
{
	namespace
	{
		constexpr uint64_t kMB{ 1024ull * 1024ull };

		[[nodiscard]] rhi::VideoMemoryStatus Status(const uint64_t usageMB, const uint64_t budgetMB)
		{
			return rhi::VideoMemoryStatus{ .budgetBytes = budgetMB * kMB, .usageBytes = usageMB * kMB };
		}

		using Limit = VideoMemoryRenderScaleLimit;
	}

	// 予算内なら制限しない。予算不明(Null デバイス)でも制限しない。
	TEST(VideoMemoryRenderScaleLimit, NoLimitWithinBudgetOrUnknown)
	{
		Limit limit{};
		EXPECT_EQ(limit.Update(Status(4000, 7000), 0, {}), 1.0f);
		EXPECT_EQ(limit.Update(rhi::VideoMemoryStatus{}, 1, {}), 1.0f);
	}

	// 超過で即座に 1 段下げ、LowerCooldownFrames 経つまで次を下げない。下限で止まる。
	TEST(VideoMemoryRenderScaleLimit, LowersStepwiseWithCooldownAndClampsToMin)
	{
		Limit limit{};
		const Limit::Settings settings{ .enabled = true, .minScale = 0.5f };
		uint64_t frame{ 1000 };

		EXPECT_FLOAT_EQ(limit.Update(Status(7500, 7000), frame, settings), Limit::StepFactor);
		EXPECT_FLOAT_EQ(limit.Update(Status(7500, 7000), frame + Limit::LowerCooldownFrames - 1, settings), Limit::StepFactor)
			<< "待ち時間の前に次を下げた(前の段の効果が使用量に出る前)";
		frame += Limit::LowerCooldownFrames;
		EXPECT_FLOAT_EQ(limit.Update(Status(7500, 7000), frame, settings), Limit::StepFactor * Limit::StepFactor);

		for (int32_t i{ 0 }; i < 20; ++i)
		{
			frame += Limit::LowerCooldownFrames;
			(void)limit.Update(Status(7500, 7000), frame, settings);
		}
		EXPECT_FLOAT_EQ(limit.Limit(), 0.5f);
	}

	// 空きが RaiseHeadroomRatio 以上あって待ちが過ぎたら 1 段戻す。空きが足りなければ戻さない。最後は 1 にそろう。
	TEST(VideoMemoryRenderScaleLimit, RaisesBackWhenHeadroomAppears)
	{
		Limit limit{};
		uint64_t frame{ 0 };
		(void)limit.Update(Status(7500, 7000), frame, {});
		ASSERT_LT(limit.Limit(), 1.0f);

		// 空き 5%(< 10%)= 戻さない。
		frame += Limit::InitialRaiseCooldownFrames;
		EXPECT_LT(limit.Update(Status(6650, 7000), frame, {}), 1.0f);

		// 空き 20% = 戻す(1 段で 1.0 に戻る)。
		EXPECT_EQ(limit.Update(Status(5600, 7000), frame, {}), 1.0f);
	}

	// 戻した直後にまた超過したら、次に戻すまでの待ちが倍になる(下げる⇔戻すの振動を抑える)。
	TEST(VideoMemoryRenderScaleLimit, BacksOffRaiseAfterRelapse)
	{
		Limit limit{};
		uint64_t frame{ 0 };
		(void)limit.Update(Status(7500, 7000), frame, {});
		frame += Limit::InitialRaiseCooldownFrames;
		ASSERT_EQ(limit.Update(Status(5600, 7000), frame, {}), 1.0f);

		// 戻した直後に超過(LowerCooldownFrames は過ぎている)→ 下げ、raise の待ちは 2 倍。
		frame += Limit::LowerCooldownFrames;
		ASSERT_LT(limit.Update(Status(7500, 7000), frame, {}), 1.0f);

		frame += Limit::InitialRaiseCooldownFrames;
		EXPECT_LT(limit.Update(Status(5600, 7000), frame, {}), 1.0f) << "振動の抑止が効いていない";
		frame += Limit::InitialRaiseCooldownFrames;
		EXPECT_EQ(limit.Update(Status(5600, 7000), frame, {}), 1.0f);
	}

	// 無効化で即座に制限を解除する。
	TEST(VideoMemoryRenderScaleLimit, DisableResetsLimit)
	{
		Limit limit{};
		(void)limit.Update(Status(7500, 7000), 0, {});
		ASSERT_LT(limit.Limit(), 1.0f);
		EXPECT_EQ(limit.Update(Status(7500, 7000), 1, Limit::Settings{ .enabled = false }), 1.0f);
	}
}
