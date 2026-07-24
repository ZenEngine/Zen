#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Input/UiFocusManager.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiVisibilityTest, HiddenKeepsLayoutCollapsedRemovesIt)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto middle{ Image().PreferredSize(Vector2f{ 50.0f, 30.0f }).Build() };
		UiImage* const middlePtr{ middle.get() };
		auto stack{ VStack().Spacing(10.0f).Children(
			Image().PreferredSize(Vector2f{ 50.0f, 20.0f }),
			std::move(middle),
			Image().PreferredSize(Vector2f{ 50.0f, 10.0f })).Build() };
		UiStackPanel* const panel{ stack.get() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();

		const auto last{ [&] { return panel->GetChildren()[2].get(); } };
		EXPECT_EQ(last()->GetArrangedRect(), (UiRect{ 0.0f, 70.0f, 50.0f, 10.0f }));

		// Hidden: 描画されないがレイアウトは占有したまま(位置が変わらない)。
		middlePtr->SetVisibility(UiVisibility::Hidden);
		root.UpdateLayout();
		EXPECT_EQ(last()->GetArrangedRect(), (UiRect{ 0.0f, 70.0f, 50.0f, 10.0f }));
		EXPECT_FALSE(middlePtr->IsPaintVisible());

		// Collapsed: レイアウトから詰める(spacing ごと消える)。
		middlePtr->SetVisibility(UiVisibility::Collapsed);
		root.UpdateLayout();
		EXPECT_EQ(last()->GetArrangedRect(), (UiRect{ 0.0f, 30.0f, 50.0f, 10.0f }));

		// 復帰。
		middlePtr->SetVisibility(UiVisibility::Visible);
		root.UpdateLayout();
		EXPECT_EQ(last()->GetArrangedRect(), (UiRect{ 0.0f, 70.0f, 50.0f, 10.0f }));
	}

	TEST(UiVisibilityTest, HiddenAndCollapsedSkipPaint)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto image{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f }).Build() };
		UiImage* const imagePtr{ image.get() };
		root.SetContent(Overlay().Children(std::move(image)).Build());
		root.UpdateLayout();

		UiDrawList drawList{};
		EXPECT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_FALSE(drawList.IsEmpty());

		imagePtr->SetVisibility(UiVisibility::Hidden);
		root.UpdateLayout();
		EXPECT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_TRUE(drawList.IsEmpty());
	}

	TEST(UiVisibilityTest, SelfVersusSubtreeHitTransparency)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		// 奥: 全面 Image(Visible)。手前: パネルの中に小さな Image(Visible)。
		auto bottom{ Image().PreferredSize(Vector2f{ 200.0f, 200.0f }).Build() };
		UiImage* const bottomPtr{ bottom.get() };
		auto inner{ Image().PreferredSize(Vector2f{ 50.0f, 50.0f }).Build() };
		UiImage* const innerPtr{ inner.get() };
		auto panel{ Overlay().Anchors(UiAnchorPreset::Fill).Children(std::move(inner)).Build() };
		UiOverlay* const panelPtr{ panel.get() };

		auto content{ Overlay().Children(std::move(bottom), std::move(panel)).Build() };
		UiOverlay* const contentPtr{ content.get() };
		root.SetContent(std::move(content));
		root.UpdateLayout();

		// 既定(SelfHitTestInvisible): パネル自身は透過、子は当たる。
		EXPECT_EQ(UiHitTest::Query(*contentPtr, Vector2f{ 25.0f, 25.0f }), innerPtr);
		EXPECT_EQ(UiHitTest::Query(*contentPtr, Vector2f{ 150.0f, 150.0f }), bottomPtr);

		// HitTestInvisible: サブツリーごと透過(子にも当たらない)。
		panelPtr->SetVisibility(UiVisibility::HitTestInvisible);
		EXPECT_EQ(UiHitTest::Query(*contentPtr, Vector2f{ 25.0f, 25.0f }), bottomPtr);

		// Visible: パネル自身も当たる(空き領域を塞ぐ=モーダル面等)。
		panelPtr->SetVisibility(UiVisibility::Visible);
		EXPECT_EQ(UiHitTest::Query(*contentPtr, Vector2f{ 150.0f, 150.0f }), panelPtr);
		EXPECT_EQ(UiHitTest::Query(*contentPtr, Vector2f{ 25.0f, 25.0f }), innerPtr);	// 子が手前
	}

	TEST(UiVisibilityTest, HiddenExcludedFromFocusNavigation)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto first{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build() };
		auto second{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build() };
		UiButton* const firstPtr{ first.get() };
		UiButton* const secondPtr{ second.get() };
		root.SetContent(VStack().Children(std::move(first), std::move(second)).Build());
		root.UpdateLayout();

		firstPtr->SetVisibility(UiVisibility::Hidden);
		UiFocusManager& focus{ root.GetInputDispatcher().GetFocusManager() };
		focus.Navigate(UiNavAction::Down, root.GetContent());
		EXPECT_EQ(focus.GetFocused(), secondPtr);	// Hidden はナビ対象外
	}
}
