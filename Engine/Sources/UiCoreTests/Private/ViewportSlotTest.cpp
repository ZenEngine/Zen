#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnCore/Containers/Span.h>
#include <ZnUiCore/UiViewportSlotItem.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <ZnUiCore/Input/UiHitTest.h>

#include <memory>
#include <utility>

// UiViewportSlot: 矩形の真実を UI layout に置く「シーン viewport の合成先スロット」。
// - paint で arranged 矩形が UiViewportSlotItem として発行される(paint 順=木順)
// - 既定 SelfHitTestInvisible = 自身は入力を消費しない(空き領域はカメラへ素通り)
namespace zen::ui::test
{
	namespace
	{
		TEST(ViewportSlotTest, EmitsArrangedRectInPaintOrder)
		{
			UiRoot root{};
			root.SetViewportSize(Vector2f{ 1280.0f, 720.0f });

			auto overlay{ std::make_unique<UiOverlay>() };
			auto mainSlot{ std::make_unique<UiViewportSlot>() };
			mainSlot->SetViewportId(11u);
			mainSlot->SetAnchors(UiAnchorPreset::Fill);
			overlay->AddChild(std::move(mainSlot));

			auto previewSlot{ std::make_unique<UiViewportSlot>() };
			previewSlot->SetViewportId(22u);
			previewSlot->SetAnchors(UiAnchorPreset::BottomRight);
			previewSlot->SetAnchorOffset(Vector2f{ -16.0f, -16.0f });
			previewSlot->SetPreferredSize(Vector2f{ 480.0f, 270.0f });
			overlay->AddChild(std::move(previewSlot));

			root.SetContent(std::move(overlay));
			root.UpdateLayout();

			UiDrawList drawList{};
			ASSERT_TRUE(root.PaintIfNeeded(drawList));

			const Span<const UiViewportSlotItem> slots{ root.GetViewportSlots() };
			ASSERT_EQ(slots.size(), 2u);
			// リスト順=合成順=paint 走査順(木順)。main が下、preview が上(手動の順序値は持たない)。
			EXPECT_EQ(slots[0].viewportId, 11u);
			EXPECT_EQ(slots[0].rect, (UiRect{ 0.0f, 0.0f, 1280.0f, 720.0f }));
			EXPECT_EQ(slots[1].viewportId, 22u);
			// BottomRight 点アンカー(pivot=右下)+ offset(-16,-16): 右下 16px マージンの 480x270。
			EXPECT_EQ(slots[1].rect, (UiRect{ 1280.0f - 480.0f - 16.0f, 720.0f - 270.0f - 16.0f, 480.0f, 270.0f }));
		}

		TEST(ViewportSlotTest, SteadyFrameKeepsLastSlots)
		{
			UiRoot root{};
			root.SetViewportSize(Vector2f{ 800.0f, 600.0f });
			auto slot{ std::make_unique<UiViewportSlot>() };
			slot->SetViewportId(7u);
			slot->SetAnchors(UiAnchorPreset::Fill);
			root.SetContent(std::move(slot));
			root.UpdateLayout();

			UiDrawList drawList{};
			ASSERT_TRUE(root.PaintIfNeeded(drawList));
			ASSERT_EQ(root.GetViewportSlots().size(), 1u);

			// 定常フレーム(再記録なし): drawList と同じく前回のスロットが残る。
			EXPECT_FALSE(root.PaintIfNeeded(drawList));
			EXPECT_EQ(root.GetViewportSlots().size(), 1u);
			EXPECT_EQ(root.GetViewportSlots()[0].viewportId, 7u);
		}

		TEST(ViewportSlotTest, DefaultVisibilityDoesNotHitTest)
		{
			UiRoot root{};
			root.SetViewportSize(Vector2f{ 800.0f, 600.0f });
			auto slot{ std::make_unique<UiViewportSlot>() };
			slot->SetViewportId(7u);
			slot->SetAnchors(UiAnchorPreset::Fill);
			UiViewportSlot* slotRaw{ slot.get() };
			root.SetContent(std::move(slot));
			root.UpdateLayout();

			// 既定 SelfHitTestInvisible: スロット自身はヒットしない=入力は後段(カメラ)へ素通りする。
			EXPECT_EQ(UiHitTest::Query(*slotRaw, Vector2f{ 400.0f, 300.0f }), nullptr);

			// 未設定 id(0)は発行しない。
			auto unsetSlot{ std::make_unique<UiViewportSlot>() };
			unsetSlot->SetAnchors(UiAnchorPreset::Fill);
			// 連続フレームの SetContent assert を避ける(画面遷移相当のフレームを挟む)。
			root.BeginFrame();
			root.BeginFrame();
			root.SetContent(std::move(unsetSlot));
			root.UpdateLayout();
			UiDrawList drawList{};
			ASSERT_TRUE(root.PaintIfNeeded(drawList));
			EXPECT_EQ(root.GetViewportSlots().size(), 0u);
		}
	}
}
