#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Input/UiFocusManager.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUiCore/Signals/UiState.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	struct MenuFixture final
	{
		UiRoot root{};
		UiButton* buttons[3]{};
		int clicks[3]{};

		MenuFixture()
		{
			root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
			auto b0{ Button().PreferredSize(Vector2f{ 200.0f, 40.0f }).OnClick([this] { ++clicks[0]; }).Build() };
			auto b1{ Button().PreferredSize(Vector2f{ 200.0f, 40.0f }).OnClick([this] { ++clicks[1]; }).Build() };
			auto b2{ Button().PreferredSize(Vector2f{ 200.0f, 40.0f }).OnClick([this] { ++clicks[2]; }).Build() };
			buttons[0] = b0.get();
			buttons[1] = b1.get();
			buttons[2] = b2.get();
			root.SetContent(VStack().Spacing(10.0f).Children(
				std::move(b0), std::move(b1), std::move(b2)).Build());
			root.UpdateLayout();
		}

		UiFocusManager& Focus() noexcept { return root.GetInputDispatcher().GetFocusManager(); }
	};

	TEST(UiFocus, LinearNavigationWithWrap)
	{
		MenuFixture fixture{};
		UiWidget* const content{ fixture.root.GetContent() };

		fixture.Focus().Navigate(UiNavAction::Down, content);
		EXPECT_EQ(fixture.Focus().GetFocused(), fixture.buttons[0]);	// 未フォーカス→先頭
		fixture.Focus().Navigate(UiNavAction::Down, content);
		EXPECT_EQ(fixture.Focus().GetFocused(), fixture.buttons[1]);
		fixture.Focus().Navigate(UiNavAction::Up, content);
		EXPECT_EQ(fixture.Focus().GetFocused(), fixture.buttons[0]);
		fixture.Focus().Navigate(UiNavAction::Up, content);
		EXPECT_EQ(fixture.Focus().GetFocused(), fixture.buttons[2]);	// wrap
	}

	TEST(UiFocus, AcceptFiresFocusedButton)
	{
		MenuFixture fixture{};
		fixture.Focus().SetFocus(fixture.buttons[1]);
		fixture.Focus().Navigate(UiNavAction::Accept, fixture.root.GetContent());
		EXPECT_EQ(fixture.clicks[1], 1);
		EXPECT_EQ(fixture.clicks[0], 0);
	}

	TEST(UiFocus, ClickMovesFocus)
	{
		MenuFixture fixture{};
		UiInputDispatcher& dispatcher{ fixture.root.GetInputDispatcher() };
		// button[1] は y=50..90。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 100.0f, 70.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 100.0f, 70.0f }, MouseButton::Left });
		dispatcher.Dispatch(1.0f / 60.0f);
		EXPECT_EQ(fixture.Focus().GetFocused(), fixture.buttons[1]);
		EXPECT_EQ(fixture.clicks[1], 1);
	}

	TEST(UiFocus, FocusChangedCallbackAndUnmountClears)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		UiState<bool> shown{ true };

		auto button{ Button().PreferredSize(Vector2f{ 100.0f, 40.0f }).Build() };
		UiButton* const buttonPtr{ button.get() };
		root.SetContent(Show([&] { return shown.Get(); }).Children(std::move(button)).Build());
		root.UpdateLayout();

		UiFocusManager& focus{ root.GetInputDispatcher().GetFocusManager() };
		focus.SetFocus(buttonPtr);
		EXPECT_EQ(focus.GetFocused(), buttonPtr);

		// 非表示 = unmount → フォーカスのぶら下がり参照が断たれる。
		shown.Set(false);
		root.GetScheduler().Flush();
		EXPECT_EQ(focus.GetFocused(), nullptr);
	}
}
