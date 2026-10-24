#include "FakeFontProvider.h"

#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Text/UiTextGeometry.h>
#include <gtest/gtest.h>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	// FakeFontProvider: 1 バイト = size*0.5 幅、高さ = size、折返し無し。
	constexpr float kSize{ 20.0f };
	constexpr float kAdvance{ kSize * FakeFontProvider::kAdvanceScale };

	[[nodiscard]] UiShapedText ShapeFake(const StringView text)
	{
		FakeFontProvider provider{};
		UiShapedText shaped{};
		provider.Shape(text, UiFontDesc{ .size = kSize }, kUiUnbounded, shaped);
		return shaped;
	}

	TEST(UiTextGeometryTest, CaretRectFollowsPenPositions)
	{
		const StringView text{ u8"abcd" };
		const UiShapedText shaped{ ShapeFake(text) };
		const uint32_t length{ static_cast<uint32_t>(text.Len()) };

		EXPECT_EQ(UiTextCaretRect(shaped, length, 0, kSize).Left(), 0.0f);
		EXPECT_EQ(UiTextCaretRect(shaped, length, 2, kSize).Left(), 2.0f * kAdvance);
		// 末尾キャレット = 最終グリフの送り末尾。
		EXPECT_EQ(UiTextCaretRect(shaped, length, 4, kSize).Left(), 4.0f * kAdvance);
		EXPECT_EQ(UiTextCaretRect(shaped, length, 4, kSize).Height(), kSize);
	}

	TEST(UiTextGeometryTest, HitTestSnapsToNearestBoundary)
	{
		const StringView text{ u8"abcd" };
		const UiShapedText shaped{ ShapeFake(text) };
		const uint32_t length{ static_cast<uint32_t>(text.Len()) };

		// 'b' の左半分 → b の前(1)、右半分 → c の前(2)。
		EXPECT_EQ(UiTextHitTest(shaped, length, Vector2f{ kAdvance * 1.2f, 5.0f }), 1u);
		EXPECT_EQ(UiTextHitTest(shaped, length, Vector2f{ kAdvance * 1.8f, 5.0f }), 2u);
		// 左外は先頭、右外は末尾。
		EXPECT_EQ(UiTextHitTest(shaped, length, Vector2f{ -50.0f, 5.0f }), 0u);
		EXPECT_EQ(UiTextHitTest(shaped, length, Vector2f{ 500.0f, 5.0f }), 4u);
		// 上下外は唯一の行へ吸着。
		EXPECT_EQ(UiTextHitTest(shaped, length, Vector2f{ kAdvance * 2.9f, -100.0f }), 3u);
	}

	TEST(UiTextGeometryTest, SelectionRectSpansCarets)
	{
		const StringView text{ u8"abcd" };
		const UiShapedText shaped{ ShapeFake(text) };
		const uint32_t length{ static_cast<uint32_t>(text.Len()) };

		TArray<UiRect> rects{};
		UiTextSelectionRects(shaped, length, 3, 1, kSize, rects);	// 逆順でも正規化される
		ASSERT_EQ(rects.Num(), 1u);
		EXPECT_EQ(rects[0].Left(), kAdvance);
		EXPECT_EQ(rects[0].Width(), 2.0f * kAdvance);
		EXPECT_EQ(rects[0].Height(), kSize);

		rects.Reset();
		UiTextSelectionRects(shaped, length, 2, 2, kSize, rects);	// 空選択は矩形なし
		EXPECT_TRUE(rects.IsEmpty());
	}

	TEST(UiTextGeometryTest, EmptyTextHasFallbackCaret)
	{
		const UiShapedText shaped{};
		const UiRect caret{ UiTextCaretRect(shaped, 0, 0, 17.0f) };
		EXPECT_EQ(caret.Left(), 0.0f);
		EXPECT_EQ(caret.Height(), 17.0f);
		EXPECT_EQ(UiTextHitTest(shaped, 0, Vector2f{ 3.0f, 3.0f }), 0u);
	}

	TEST(UiTextGeometryTest, LigatureInteriorIsInterpolated)
	{
		// 3 バイトのクラスタ(合字)1 グリフ + 1 バイト。内部位置は送り幅の按分。
		UiShapedText shaped{};
		UiTextRun& run{ shaped.runs.Emplace() };
		run.glyphs.Add(UiGlyphQuad{ UiRect{ 0.0f, 0.0f, 30.0f, 10.0f }, UiRect{} });
		run.glyphs.Add(UiGlyphQuad{ UiRect{ 30.0f, 0.0f, 10.0f, 10.0f }, UiRect{} });
		shaped.clusterIndices.Add(0);
		shaped.clusterIndices.Add(3);
		shaped.placements.Add(UiGlyphPlacement{ 0.0f, 30.0f, 0 });
		shaped.placements.Add(UiGlyphPlacement{ 30.0f, 10.0f, 0 });
		shaped.lines.Add(UiLineBox{ 0.0f, 10.0f, 8.0f, 0, 2 });
		shaped.size = Vector2f{ 40.0f, 10.0f };

		EXPECT_NEAR(UiTextCaretRect(shaped, 4, 1, 10.0f).Left(), 10.0f, 0.001f);
		EXPECT_NEAR(UiTextCaretRect(shaped, 4, 2, 10.0f).Left(), 20.0f, 0.001f);
		EXPECT_NEAR(UiTextCaretRect(shaped, 4, 3, 10.0f).Left(), 30.0f, 0.001f);
		EXPECT_NEAR(UiTextCaretRect(shaped, 4, 4, 10.0f).Left(), 40.0f, 0.001f);
	}
}
