#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Signals/UiState.h>
#include <ZnUiCore/Input/UiFocusManager.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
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

	TEST(UiWidgetHandleTest, ResolvesWhileAliveAndInvalidatesOnDestroy)
	{
		UiWidgetHandle handle{};
		{
			auto image{ Image().Build() };
			handle = image->GetHandle();
			EXPECT_EQ(UiWidget::Resolve(handle), image.get());
		}
		EXPECT_EQ(UiWidget::Resolve(handle), nullptr);

		// スロット再利用でも古いハンドルは復活しない(generation)。
		auto another{ Image().Build() };
		EXPECT_EQ(UiWidget::Resolve(handle), nullptr);
		EXPECT_EQ(UiWidget::Resolve(another->GetHandle()), another.get());
	}

	TEST(UiWidgetHandleTest, CaptureHandleAndFocusByHandle)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		UiState<bool> shown{ true };

		// ビルド式を分割せずにハンドルを確保し、遅延使用(フォーカス指定)する。
		UiWidgetHandle buttonHandle{};
		root.SetContent(Show([&] { return shown.Get(); })
			.Children(Button().PreferredSize(Vector2f{ 100.0f, 40.0f }).CaptureHandle(buttonHandle))
			.Build());
		root.UpdateLayout();

		UiFocusManager& focus{ root.GetInputDispatcher().GetFocusManager() };
		focus.SetFocus(buttonHandle);
		EXPECT_EQ(focus.GetFocused(), UiWidget::Resolve(buttonHandle));
		ASSERT_NE(focus.GetFocused(), nullptr);

		// コンテンツ破棄後のハンドル使用は安全に no-op(生ポインタなら dangling)。
		root.BeginFrame();
		root.BeginFrame();
		root.SetContent(nullptr);
		EXPECT_EQ(UiWidget::Resolve(buttonHandle), nullptr);
		focus.SetFocus(buttonHandle);	// クラッシュしない
		EXPECT_EQ(focus.GetFocused(), nullptr);
	}

	TEST(UiEnabledTest, DisabledButtonBlocksButDoesNotInteract)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		int clicks{ 0 };

		auto button{ Button().PreferredSize(Vector2f{ 100.0f, 50.0f })
			.OnClick([&] { ++clicks; }).Enabled(false).Build() };
		UiButton* const buttonPtr{ button.get() };
		root.SetContent(Overlay().Children(std::move(button)).Build());
		root.UpdateLayout();

		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		// 無効でも「塞ぐ」= 同期消費する(下のカメラ等へ通さない)。
		EXPECT_TRUE(dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f }, MouseButton::Left }));
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 50.0f, 25.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);

		EXPECT_EQ(clicks, 0);	// 反応はしない
		EXPECT_EQ(dispatcher.GetFocusManager().GetFocused(), nullptr);
		EXPECT_FALSE(buttonPtr->IsPressedVisual());

		// hover も付かない。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Move, Vector2f{ 50.0f, 25.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_FALSE(buttonPtr->IsHovered());
	}

	TEST(UiEnabledTest, AncestorDisableAffectsSubtree)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		int clicks{ 0 };

		auto button{ Button().PreferredSize(Vector2f{ 100.0f, 50.0f }).OnClick([&] { ++clicks; }).Build() };
		UiButton* const buttonPtr{ button.get() };
		auto panel{ Overlay().Children(std::move(button)).Build() };
		UiOverlay* const panelPtr{ panel.get() };
		root.SetContent(std::move(panel));
		root.UpdateLayout();

		panelPtr->SetEnabled(false);
		EXPECT_TRUE(buttonPtr->IsEnabled());
		EXPECT_FALSE(buttonPtr->IsEnabledInHierarchy());

		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 50.0f, 25.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(clicks, 0);
	}

	TEST(UiEnabledTest, DisabledExcludedFromFocusNavigation)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto first{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Enabled(false).Build() };
		auto second{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build() };
		UiButton* const secondPtr{ second.get() };
		root.SetContent(VStack().Children(std::move(first), std::move(second)).Build());
		root.UpdateLayout();

		UiFocusManager& focus{ root.GetInputDispatcher().GetFocusManager() };
		focus.Navigate(UiNavAction::Down, root.GetContent());
		EXPECT_EQ(focus.GetFocused(), secondPtr);
	}
}
