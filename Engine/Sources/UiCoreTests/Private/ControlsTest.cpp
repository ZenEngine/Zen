#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUiCore/Widgets/UiSlider.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	TEST(UiCheckBoxTest, ClickAndAcceptToggle)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		int changes{ 0 };
		bool lastValue{ false };

		auto checkBox{ CheckBox().OnChanged([&](const bool value) { ++changes; lastValue = value; }).Build() };
		UiCheckBox* const checkPtr{ checkBox.get() };
		root.SetContent(Overlay().Children(std::move(checkBox)).Build());
		root.UpdateLayout();

		// 既定スタイル: 20x20 が左上に配置される。
		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 10.0f, 10.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 10.0f, 10.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_TRUE(checkPtr->IsChecked());
		EXPECT_EQ(changes, 1);
		EXPECT_TRUE(lastValue);
		EXPECT_EQ(dispatcher.GetFocusManager().GetFocused(), checkPtr);	// クリックでフォーカス

		// ナビ Accept でもトグル。
		dispatcher.GetFocusManager().Navigate(UiNavAction::Accept, root.GetContent());
		EXPECT_FALSE(checkPtr->IsChecked());
		EXPECT_EQ(changes, 2);

		// binding 用 SetChecked は通知しない。
		checkPtr->SetChecked(true);
		EXPECT_EQ(changes, 2);
	}

	TEST(UiSliderTest, PointerDragSetsValue)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		float reported{ -1.0f };

		auto slider{ Slider().Value(0.0f).PreferredSize(Vector2f{ 160.0f, 18.0f })
			.OnValueChanged([&](const float value) { reported = value; }).Build() };
		UiSlider* const sliderPtr{ slider.get() };
		root.SetContent(Overlay().Children(std::move(slider)).Build());
		root.UpdateLayout();

		// 中央(pad=9、トラック幅 142 → x = 9 + 71 = 80)を押す。
		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 80.0f, 9.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_NEAR(sliderPtr->GetValue(), 0.5f, 0.01f);
		EXPECT_NEAR(reported, 0.5f, 0.01f);

		// ドラッグ(キャプチャ中の Move)で追従、範囲外はクランプ。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Move, Vector2f{ 500.0f, 9.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 500.0f, 9.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_FLOAT_EQ(sliderPtr->GetValue(), 1.0f);
	}

	TEST(UiSliderTest, NavAdjustConsumesLeftRight)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 300.0f, 200.0f });

		auto slider{ Slider().Value(0.5f).Build() };
		auto other{ Button().PreferredSize(Vector2f{ 50.0f, 20.0f }).Build() };
		UiSlider* const sliderPtr{ slider.get() };
		root.SetContent(VStack().Children(std::move(slider), std::move(other)).Build());
		root.UpdateLayout();

		UiFocusManager& focus{ root.GetInputDispatcher().GetFocusManager() };
		focus.SetFocus(sliderPtr);

		// 左右は値調整として消費され、フォーカスは動かない。
		focus.Navigate(UiNavAction::Right, root.GetContent());
		EXPECT_NEAR(sliderPtr->GetValue(), 0.6f, 0.001f);
		EXPECT_EQ(focus.GetFocused(), sliderPtr);
		focus.Navigate(UiNavAction::Left, root.GetContent());
		EXPECT_NEAR(sliderPtr->GetValue(), 0.5f, 0.001f);

		// 上下は通常のフォーカス移動。
		focus.Navigate(UiNavAction::Down, root.GetContent());
		EXPECT_NE(focus.GetFocused(), sliderPtr);
	}

	TEST(UiStyleTest, StyleAppliesValues)
	{
		// CheckBox: boxSize がレイアウトに効く(観測可能なスタイル適用)。
		UiCheckBoxStyle checkStyle{};
		checkStyle.boxSize = 32.0f;

		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		auto checkBox{ CheckBox().Style(checkStyle).Build() };
		UiCheckBox* const checkPtr{ checkBox.get() };
		root.SetContent(Overlay().Children(std::move(checkBox)).Build());
		root.UpdateLayout();
		EXPECT_EQ(checkPtr->GetArrangedRect().size, (Vector2f{ 32.0f, 32.0f }));

		// Text: fontSize/color の一括適用。
		auto text{ Text().Style(UiTextStyle{ .fontSize = 24.0f, .color = LinearColor::FromSrgb(1.0f, 0.0f, 0.0f, 1.0f) }).Build() };
		EXPECT_FLOAT_EQ(text->GetFontSize(), 24.0f);
		EXPECT_EQ(text->GetColor(), (LinearColor::FromSrgb(1.0f, 0.0f, 0.0f, 1.0f)));
	}
}
