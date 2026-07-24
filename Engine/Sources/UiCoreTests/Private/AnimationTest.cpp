#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiAnimation, TransitionBlendsOverTime)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });

		auto bar{ ProgressBar().PreferredSize(Vector2f{ 100.0f, 10.0f })
			.Transition(UiProgressBar::kFillProperty, 0.2f, UiEasing::Linear).Build() };
		UiProgressBar* const barPtr{ bar.get() };
		root.SetContent(std::move(bar));
		root.UpdateLayout();

		barPtr->SetFill(0.0f);	// 1.0 → 0.0 へ 0.2s 線形
		EXPECT_TRUE(barPtr->IsFillAnimating());
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 1.0f);	// 開始スナップショット
		EXPECT_FLOAT_EQ(barPtr->GetTargetFill(), 0.0f);

		root.TickAnimations(0.1f);
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 0.5f);

		root.TickAnimations(0.1f);
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 0.0f);
		EXPECT_FALSE(barPtr->IsFillAnimating());
		EXPECT_FALSE(root.GetAnimationClock().HasActiveTracks());
	}

	TEST(UiAnimation, RetargetBlendsFromCurrentValue)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });

		auto bar{ ProgressBar().Transition(UiProgressBar::kFillProperty, 0.2f, UiEasing::Linear).Build() };
		UiProgressBar* const barPtr{ bar.get() };
		root.SetContent(std::move(bar));
		root.UpdateLayout();

		barPtr->SetFill(0.0f);
		root.TickAnimations(0.1f);	// 中間値 0.5
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 0.5f);

		// 遷移中の再Set: 「今見えている値」からブレンドし直す(中断可能遷移)。
		barPtr->SetFill(1.0f);
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 0.5f);	// ジャンプしない
		root.TickAnimations(0.1f);					// 0.5 → 1.0 の半分
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 0.75f);
		root.TickAnimations(0.1f);
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 1.0f);
	}

	TEST(UiAnimation, NoTransitionAppliesImmediately)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });

		auto bar{ ProgressBar().Build() };
		UiProgressBar* const barPtr{ bar.get() };
		root.SetContent(std::move(bar));

		barPtr->SetFill(0.25f);
		EXPECT_FALSE(barPtr->IsFillAnimating());
		EXPECT_FLOAT_EQ(barPtr->GetFill(), 0.25f);
	}

	TEST(UiAnimation, SameTargetIsNoOp)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });

		auto bar{ ProgressBar().Transition(UiProgressBar::kFillProperty, 0.2f, UiEasing::Linear).Build() };
		UiProgressBar* const barPtr{ bar.get() };
		root.SetContent(std::move(bar));

		barPtr->SetFill(1.0f);	// 既に目標が 1.0
		EXPECT_FALSE(barPtr->IsFillAnimating());
	}

	TEST(UiAnimation, WidgetDestructionStopsTrack)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });

		auto bar{ ProgressBar().Transition(UiProgressBar::kFillProperty, 1.0f, UiEasing::Linear).Build() };
		UiProgressBar* const barPtr{ bar.get() };
		root.SetContent(std::move(bar));
		barPtr->SetFill(0.0f);
		EXPECT_TRUE(root.GetAnimationClock().HasActiveTracks());

		// コンテンツ破棄(スロットの dtor が稼働トラックを自動停止する)。
		root.BeginFrame();
		root.BeginFrame();
		root.SetContent(nullptr);
		EXPECT_FALSE(root.GetAnimationClock().HasActiveTracks());
		root.TickAnimations(0.1f);	// クラッシュしない
	}
}
