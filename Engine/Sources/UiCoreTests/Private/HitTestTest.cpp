#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiHitTestQuery, TopmostSiblingWins)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto bottom{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f }).Build() };
		auto top{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f }).AnchorOffset(Vector2f{ 50.0f, 50.0f }).Build() };
		UiImage* const bottomPtr{ bottom.get() };
		UiImage* const topPtr{ top.get() };

		auto overlay{ Overlay().Children(std::move(bottom), std::move(top)).Build() };
		UiOverlay* const overlayPtr{ overlay.get() };
		root.SetContent(std::move(overlay));
		root.UpdateLayout();

		// 重なり領域では後の兄弟(手前)が勝つ。
		EXPECT_EQ(UiHitTest::Query(*overlayPtr, Vector2f{ 75.0f, 75.0f }), topPtr);
		// 手前が居ない領域では奥。
		EXPECT_EQ(UiHitTest::Query(*overlayPtr, Vector2f{ 25.0f, 25.0f }), bottomPtr);
		// パネル自身は透過(空き領域は nullptr)。
		EXPECT_EQ(UiHitTest::Query(*overlayPtr, Vector2f{ 190.0f, 190.0f }), nullptr);
	}

	TEST(UiHitTestQuery, HitTestInvisibleIsTransparent)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto below{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f }).Build() };
		auto decoration{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f })
			.Visibility(UiVisibility::SelfHitTestInvisible).Build() };
		UiImage* const belowPtr{ below.get() };

		auto overlay{ Overlay().Children(std::move(below), std::move(decoration)).Build() };
		UiOverlay* const overlayPtr{ overlay.get() };
		root.SetContent(std::move(overlay));
		root.UpdateLayout();

		EXPECT_EQ(UiHitTest::Query(*overlayPtr, Vector2f{ 50.0f, 50.0f }), belowPtr);
	}

	TEST(UiHitTestQuery, InvisibleSubtreeIsSkipped)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto image{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f }).Visibility(UiVisibility::Hidden).Build() };
		auto overlay{ Overlay().Children(std::move(image)).Build() };
		UiOverlay* const overlayPtr{ overlay.get() };
		root.SetContent(std::move(overlay));
		root.UpdateLayout();

		EXPECT_EQ(UiHitTest::Query(*overlayPtr, Vector2f{ 50.0f, 50.0f }), nullptr);
	}
}
