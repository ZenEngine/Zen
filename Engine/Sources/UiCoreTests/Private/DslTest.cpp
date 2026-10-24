#include <gtest/gtest.h>

#include "FakeFontProvider.h"
#include <ZnUiCore/Signals/UiState.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Geometry/UiGeometry.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	struct HudModel final
	{
		UiState<float> health{ 100.0f };
		UiState<float> maxHealth{ 100.0f };
		UiState<bool> paused{ false };
	};

	TEST(UiDsl, HudBindingUpdatesWithoutRebuild)
	{
		UiRoot root{};
		FakeFontProvider font{};
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });

		HudModel model{};

		auto statusText{ Text().FontSize(20.0f).BindText(
			[&] { return model.health.Get() > 50.0f ? u8"OK" : u8"LOW"; }).Build() };
		UiTextBlock* const statusPtr{ statusText.get() };

		root.SetContent(Overlay().Children(
			VStack().Anchors(UiAnchorPreset::TopLeft).Margin(24.0f).Spacing(8.0f).Children(
				std::move(statusText),
				Image().PreferredSize(Vector2f{ 320.0f, 18.0f }))).Build());
		root.UpdateLayout();

		EXPECT_TRUE(statusPtr->GetText().Equals(u8"OK"));

		// 値の変更は binding だけで反映される(ツリーは張り替えない=ポインタ不変が前提の設計)。
		model.health.Set(30.0f);
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_TRUE(statusPtr->GetText().Equals(u8"LOW"));
		EXPECT_TRUE(statusPtr->IsMounted());
	}

	TEST(UiDsl, PauseMenuShowToggle)
	{
		UiRoot root{};
		FakeFontProvider font{};
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });

		HudModel model{};

		auto title{ Text().Content(u8"ポーズ").FontSize(40.0f).Build() };
		UiTextBlock* const titlePtr{ title.get() };

		root.SetContent(
			Show([&] { return model.paused.Get(); })
				.Children(Overlay().Children(
					Image().Tint(LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.6f)).Anchors(UiAnchorPreset::Fill),
					VStack().Anchors(UiAnchorPreset::Center).Spacing(12.0f).Children(std::move(title))))
				.Build());
		root.UpdateLayout();
		EXPECT_FALSE(titlePtr->IsMounted());

		model.paused.Set(true);
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_TRUE(titlePtr->IsMounted());
		// u8"ポーズ" = 9バイト × 40*0.5 = 180 幅、中央 VStack の配置が効いている。
		EXPECT_EQ(titlePtr->GetArrangedRect().size, (Vector2f{ 180.0f, 40.0f }));

		model.paused.Set(false);
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_FALSE(titlePtr->IsMounted());

		// 再表示: 同じウィジェット(identity)が再マウントされ、binding も復活する。
		model.paused.Set(true);
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_TRUE(titlePtr->IsMounted());
	}

	TEST(UiDsl, MixedChildrenBuildersAndWidgets)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 100.0f, 100.0f });

		auto prebuilt{ Image().PreferredSize(Vector2f{ 10.0f, 10.0f }).Build() };
		auto stack{ VStack().Children(
			std::move(prebuilt),
			Image().PreferredSize(Vector2f{ 20.0f, 20.0f })).Build() };
		EXPECT_EQ(stack->GetChildren().size(), 2u);
	}
}

namespace
{
	using namespace zen;
	using namespace zen::ui;

	/** ビルダーを変数に持ってループで子を足すパターン(builder = std::move(builder).Children(...))。 */
	TEST(UiDslTest, ReassigningBuilderInLoopKeepsCallbacks)
	{
		UiRoot root;
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		int clicked{ -1 };
		auto column{ VStack().Spacing(4.0f) };
		for (int i{ 0 }; i < 3; ++i)
		{
			column = std::move(column).Children(
				Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).OnClick([&clicked, i] { clicked = i; }));
		}
		root.SetContent(std::move(column).Build());
		root.UpdateLayout();
		UiInputDispatcher& d{ root.GetInputDispatcher() };
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = Vector2f{ 50.0f, 80.0f } });
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = Vector2f{ 50.0f, 80.0f } });
		d.Dispatch(1.0f / 60.0f);
		EXPECT_EQ(clicked, 2);
	}
}
