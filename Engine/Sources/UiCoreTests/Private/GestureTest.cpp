#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Delegate/Delegate.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>
#include <memory>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	/** ボタン(0,0,100,50)を持つルートを作る共通セットアップ。 */
	struct ButtonFixture final
	{
		UiRoot root{};
		UiButton* button{ nullptr };
		int clicks{ 0 };

		explicit ButtonFixture(const float multiClickGuard = 0.0f)
		{
			root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
			auto built{ Button().PreferredSize(Vector2f{ 100.0f, 50.0f })
				.MultiClickGuard(multiClickGuard)
				.OnClick([this] { ++clicks; }).Build() };
			button = built.get();
			root.SetContent(Overlay().Children(std::move(built)).Build());
			root.UpdateLayout();
		}

		UiInputDispatcher& Dispatcher() noexcept { return root.GetInputDispatcher(); }

		bool Send(const UiPointerEventType type, const Vector2f position)
		{
			return Dispatcher().QueuePointerEvent(UiPointerEvent{ type, position, MouseButton::Left });
		}
	};

	TEST(UiGesture, ClickInsideFires)
	{
		ButtonFixture fixture{};
		EXPECT_TRUE(fixture.Send(UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f }));	// UIが消費
		EXPECT_TRUE(fixture.Send(UiPointerEventType::Up, Vector2f{ 50.0f, 25.0f }));
		fixture.Dispatcher().Dispatch(kFrame);
		EXPECT_EQ(fixture.clicks, 1);
		EXPECT_EQ(fixture.Dispatcher().GetPointerCapture(), nullptr);	// Up で解放
	}

	TEST(UiGesture, ReleaseOutsideDoesNotFire)
	{
		ButtonFixture fixture{};
		fixture.Send(UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f });
		// 押下中(キャプチャ中)の Move も UI が消費する(カメラへ漏れない)。
		EXPECT_TRUE(fixture.Send(UiPointerEventType::Move, Vector2f{ 150.0f, 150.0f }));
		fixture.Send(UiPointerEventType::Up, Vector2f{ 150.0f, 150.0f });
		fixture.Dispatcher().Dispatch(kFrame);
		EXPECT_EQ(fixture.clicks, 0);	// 領域外 release はキャンセル
	}

	TEST(UiGesture, DownOutsideIsNotConsumed)
	{
		ButtonFixture fixture{};
		EXPECT_FALSE(fixture.Send(UiPointerEventType::Down, Vector2f{ 150.0f, 150.0f }));
	}

	TEST(UiGesture, HoverEnterLeave)
	{
		ButtonFixture fixture{};
		fixture.Send(UiPointerEventType::Move, Vector2f{ 50.0f, 25.0f });
		fixture.Dispatcher().Dispatch(kFrame);
		EXPECT_TRUE(fixture.button->IsHovered());
		EXPECT_EQ(fixture.Dispatcher().GetHovered(), fixture.button);

		fixture.Send(UiPointerEventType::Move, Vector2f{ 150.0f, 150.0f });
		fixture.Dispatcher().Dispatch(kFrame);
		EXPECT_FALSE(fixture.button->IsHovered());
	}

	TEST(UiGesture, MultiClickGuardSuppressesRapidClicks)
	{
		ButtonFixture fixture{ 0.5f };
		// hover を確立(ガード時間の前進はキャプチャ/ホバー中の TickGestures が担う)。
		fixture.Send(UiPointerEventType::Move, Vector2f{ 50.0f, 25.0f });
		fixture.Dispatcher().Dispatch(kFrame);

		const auto click{ [&]
		{
			fixture.Send(UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f });
			fixture.Send(UiPointerEventType::Up, Vector2f{ 50.0f, 25.0f });
			fixture.Dispatcher().Dispatch(kFrame);
		} };

		click();
		EXPECT_EQ(fixture.clicks, 1);
		click();	// 直後の連打は無視
		EXPECT_EQ(fixture.clicks, 1);

		// ガード時間経過(ホバー中なのでジェスチャ時間が前進する)。
		for (int i{ 0 }; i < 40; ++i)
		{
			fixture.Dispatcher().Dispatch(kFrame);	// 40/60 ≈ 0.67s > 0.5s
		}
		click();
		EXPECT_EQ(fixture.clicks, 2);
	}

	TEST(UiGesture, LongPressFiresAfterThreshold)
	{
		ButtonFixture fixture{};
		int longPresses{ 0 };
		auto longPress{ std::make_unique<UiLongPressGesture>() };
		longPress->thresholdSeconds = 0.5f;
		longPress->onLongPress = TDelegate<void()>::CreateLambda([&] { ++longPresses; });
		fixture.button->AddGesture(std::move(longPress));

		fixture.Send(UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f });
		fixture.Dispatcher().Dispatch(0.3f);
		EXPECT_EQ(longPresses, 0);
		fixture.Dispatcher().Dispatch(0.3f);	// 累計 0.6s
		EXPECT_EQ(longPresses, 1);
		fixture.Dispatcher().Dispatch(0.3f);	// 1回きり
		EXPECT_EQ(longPresses, 1);
		EXPECT_EQ(fixture.clicks, 0);	// まだ Up していない
	}

	TEST(UiGesture, LongPressCanceledByMove)
	{
		ButtonFixture fixture{};
		int longPresses{ 0 };
		auto longPress{ std::make_unique<UiLongPressGesture>() };
		longPress->thresholdSeconds = 0.5f;
		longPress->moveTolerance = 8.0f;
		longPress->onLongPress = TDelegate<void()>::CreateLambda([&] { ++longPresses; });
		fixture.button->AddGesture(std::move(longPress));

		fixture.Send(UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f });
		fixture.Send(UiPointerEventType::Move, Vector2f{ 80.0f, 25.0f });	// 閾値超の移動
		fixture.Dispatcher().Dispatch(1.0f);
		EXPECT_EQ(longPresses, 0);
	}

	TEST(UiGesture, RepeatFiresImmediatelyThenAtInterval)
	{
		ButtonFixture fixture{};
		int repeats{ 0 };
		auto repeat{ std::make_unique<UiRepeatGesture>() };
		repeat->initialDelaySeconds = 0.4f;
		repeat->intervalSeconds = 0.1f;
		repeat->onRepeat = TDelegate<void()>::CreateLambda([&] { ++repeats; });
		fixture.button->AddGesture(std::move(repeat));

		fixture.Send(UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f });
		fixture.Dispatcher().Dispatch(0.0f);
		EXPECT_EQ(repeats, 1);	// 押下で即1回

		fixture.Dispatcher().Dispatch(0.39f);
		EXPECT_EQ(repeats, 1);	// initialDelay 前
		fixture.Dispatcher().Dispatch(0.02f);	// 0.41s
		EXPECT_EQ(repeats, 2);
		fixture.Dispatcher().Dispatch(0.2f);	// +2 インターバル
		EXPECT_EQ(repeats, 4);

		fixture.Send(UiPointerEventType::Up, Vector2f{ 50.0f, 25.0f });
		fixture.Dispatcher().Dispatch(1.0f);
		EXPECT_EQ(repeats, 4);	// 解放後は止まる
	}
}
