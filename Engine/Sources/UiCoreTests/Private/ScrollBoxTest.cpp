#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	/** 100x100 のスクロールボックスに 30px アイテム 10 個(コンテンツ 300、max 200)。 */
	struct ScrollFixture final
	{
		UiRoot root{};
		UiScrollBox* scrollBox{ nullptr };
		UiStackPanel* content{ nullptr };
		int clicks{ 0 };

		ScrollFixture()
		{
			root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
			auto stack{ VStack().Build() };
			content = stack.get();
			// 先頭はボタン(バブリング/クリック検証用)、残りは Image。
			content->AddChild(Button().PreferredSize(Vector2f{ 100.0f, 30.0f })
				.OnClick([this] { ++clicks; }).Build());
			for (int i{ 1 }; i < 10; ++i)
			{
				content->AddChild(Image().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build());
			}
			auto box{ ScrollBox().PreferredSize(Vector2f{ 100.0f, 100.0f }).Children(std::move(stack)).Build() };
			scrollBox = box.get();
			root.SetContent(Overlay().Children(std::move(box)).Build());
			root.UpdateLayout();
		}

		UiInputDispatcher& Dispatcher() noexcept { return root.GetInputDispatcher(); }

		void Frame(const float deltaSeconds = kFrame)
		{
			Dispatcher().Dispatch(deltaSeconds);
			root.GetScheduler().Flush();
			root.TickAnimations(deltaSeconds);
			root.UpdateLayout();
		}

		bool Wheel(const float deltaY, const Vector2f position = Vector2f{ 50.0f, 50.0f })
		{
			return Dispatcher().QueuePointerEvent(UiPointerEvent{
				.type = UiPointerEventType::Wheel, .position = position, .wheelDelta = Vector2f{ 0.0f, deltaY } });
		}
	};

	TEST(UiScrollBoxTest, WheelScrollsAndClamps)
	{
		ScrollFixture fixture{};
		EXPECT_EQ(fixture.scrollBox->GetMaxScrollOffset(), 200.0f);

		// ホイール下(負)= 下へスクロール。
		EXPECT_TRUE(fixture.Wheel(-1.0f));
		fixture.Frame();
		EXPECT_FLOAT_EQ(fixture.scrollBox->GetTargetScrollOffset(), 60.0f);
		fixture.Frame(0.5f);	// スムーススクロール完了
		EXPECT_FLOAT_EQ(fixture.scrollBox->GetScrollOffset(), 60.0f);
		// コンテンツが上へずれている。
		EXPECT_FLOAT_EQ(fixture.content->GetArrangedRect().Top(), -60.0f);

		// 大きく回しても max でクランプ。
		fixture.Wheel(-10.0f);
		fixture.Frame();
		EXPECT_FLOAT_EQ(fixture.scrollBox->GetTargetScrollOffset(), 200.0f);

		// 上端超えは 0 でクランプ(端でも消費はする)。
		EXPECT_TRUE(fixture.Wheel(10.0f));
		fixture.Frame();
		EXPECT_FLOAT_EQ(fixture.scrollBox->GetTargetScrollOffset(), 0.0f);
	}

	TEST(UiScrollBoxTest, WheelOutsideIsNotConsumed)
	{
		ScrollFixture fixture{};
		EXPECT_FALSE(fixture.Wheel(-1.0f, Vector2f{ 150.0f, 150.0f }));	// ボックス外
	}

	TEST(UiScrollBoxTest, ClippedChildrenAreNotHitOrPainted)
	{
		ScrollFixture fixture{};
		UiWidget* const contentRoot{ fixture.root.GetContent() };

		// 表示範囲(y 0..100)内のアイテムは当たる。
		EXPECT_NE(UiHitTest::Query(*contentRoot, Vector2f{ 50.0f, 50.0f }), nullptr);
		// 画面外(y 150)はスクロールボックスの矩形外 → コンテンツは当たらない。
		EXPECT_EQ(UiHitTest::Query(*contentRoot, Vector2f{ 50.0f, 150.0f }), nullptr);

		// スクロール後は奥のアイテムが表示範囲に入り、当たるようになる。
		fixture.Wheel(-10.0f);	// → max 200
		fixture.Frame(0.5f);
		UiWidget* const hit{ UiHitTest::Query(*contentRoot, Vector2f{ 50.0f, 50.0f }) };
		ASSERT_NE(hit, nullptr);
		// コンテンツ座標 y=250 のアイテム(index 8)が画面 y=50 に来ている。
		EXPECT_EQ(hit, fixture.content->GetChildren()[8].get());
	}

	TEST(UiScrollBoxTest, WheelOverInnerButtonBubblesToScrollBox)
	{
		ScrollFixture fixture{};
		// 先頭ボタン(y 0..30)の上でホイール: ボタンは wheel を消費せず ScrollBox へバブリング。
		EXPECT_TRUE(fixture.Wheel(-1.0f, Vector2f{ 50.0f, 15.0f }));
		fixture.Frame();
		EXPECT_FLOAT_EQ(fixture.scrollBox->GetTargetScrollOffset(), 60.0f);
		EXPECT_EQ(fixture.clicks, 0);
		EXPECT_FALSE(fixture.root.GetContent() == nullptr);
	}

	TEST(UiScrollBoxTest, ClickInsideScrollBoxStillWorks)
	{
		ScrollFixture fixture{};
		fixture.Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 50.0f, 15.0f }, MouseButton::Left });
		fixture.Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 50.0f, 15.0f }, MouseButton::Left });
		fixture.Frame();
		EXPECT_EQ(fixture.clicks, 1);
	}
}
