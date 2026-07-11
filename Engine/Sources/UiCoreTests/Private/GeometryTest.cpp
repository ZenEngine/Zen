#include <gtest/gtest.h>

#include <ZnUiCore/Geometry/UiGeometry.h>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiGeometry, RectBasics)
	{
		constexpr UiRect rect{ 10.0f, 20.0f, 100.0f, 50.0f };
		EXPECT_FLOAT_EQ(rect.Left(), 10.0f);
		EXPECT_FLOAT_EQ(rect.Top(), 20.0f);
		EXPECT_FLOAT_EQ(rect.Right(), 110.0f);
		EXPECT_FLOAT_EQ(rect.Bottom(), 70.0f);
		EXPECT_EQ(rect.Center(), (Vector2f{ 60.0f, 45.0f }));
		EXPECT_FALSE(rect.IsEmpty());
		EXPECT_TRUE((UiRect{ 0.0f, 0.0f, 0.0f, 10.0f }).IsEmpty());
	}

	TEST(UiGeometry, RectFromMinMax)
	{
		constexpr UiRect rect{ UiRect::FromMinMax(Vector2f{ 5.0f, 5.0f }, Vector2f{ 15.0f, 25.0f }) };
		EXPECT_EQ(rect, (UiRect{ 5.0f, 5.0f, 10.0f, 20.0f }));
	}

	TEST(UiGeometry, RectContainsIsHalfOpen)
	{
		constexpr UiRect rect{ 0.0f, 0.0f, 10.0f, 10.0f };
		EXPECT_TRUE(rect.Contains(Vector2f{ 0.0f, 0.0f }));
		EXPECT_TRUE(rect.Contains(Vector2f{ 9.9f, 9.9f }));
		// 右端・下端は含まない(隣接する矩形と二重ヒットしない)。
		EXPECT_FALSE(rect.Contains(Vector2f{ 10.0f, 5.0f }));
		EXPECT_FALSE(rect.Contains(Vector2f{ 5.0f, 10.0f }));
	}

	TEST(UiGeometry, RectIntersect)
	{
		constexpr UiRect a{ 0.0f, 0.0f, 10.0f, 10.0f };
		constexpr UiRect b{ 5.0f, 5.0f, 10.0f, 10.0f };
		EXPECT_EQ(a.Intersect(b), (UiRect{ 5.0f, 5.0f, 5.0f, 5.0f }));

		constexpr UiRect apart{ 20.0f, 20.0f, 5.0f, 5.0f };
		EXPECT_TRUE(a.Intersect(apart).IsEmpty());
		EXPECT_FALSE(a.Overlaps(apart));
		EXPECT_TRUE(a.Overlaps(b));
	}

	TEST(UiGeometry, RectDeflate)
	{
		constexpr UiRect rect{ 0.0f, 0.0f, 100.0f, 50.0f };
		constexpr UiMargin margin{ 10.0f, 5.0f, 20.0f, 15.0f };
		EXPECT_EQ(rect.Deflate(margin), (UiRect{ 10.0f, 5.0f, 70.0f, 30.0f }));

		// 過大な margin はサイズ0にクランプ(負サイズを作らない)。
		constexpr UiMargin huge{ 80.0f, 40.0f, 80.0f, 40.0f };
		EXPECT_TRUE(rect.Deflate(huge).IsEmpty());
	}

	TEST(UiGeometry, AnchorPresets)
	{
		EXPECT_TRUE(UiAnchors::FromPreset(UiAnchorPreset::TopLeft).IsPoint());
		EXPECT_EQ(UiAnchors::FromPreset(UiAnchorPreset::Center).min, (Vector2f{ 0.5f, 0.5f }));
		EXPECT_EQ(UiAnchors::FromPreset(UiAnchorPreset::BottomRight).max, (Vector2f{ 1.0f, 1.0f }));

		constexpr UiAnchors fill{ UiAnchors::FromPreset(UiAnchorPreset::Fill) };
		EXPECT_FALSE(fill.IsPoint());
		EXPECT_EQ(fill.min, Vector2f::Zero);
		EXPECT_EQ(fill.max, Vector2f::One);
	}
}
