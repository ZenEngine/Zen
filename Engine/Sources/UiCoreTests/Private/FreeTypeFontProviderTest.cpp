#include <ZnCore/Misc/Paths.h>
#include <ZnUiCore/Text/FreeTypeFontProvider.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Text/UiTextGeometry.h>
#include <gtest/gtest.h>

#include <cmath>
#include <memory>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr uint32_t kAtlasBaseTexture{ 1000 };

	/** Engine/Assets/Fonts の Noto Sans CJK JP を読む(無ければ skip 用に nullptr)。 */
	[[nodiscard]] std::unique_ptr<FreeTypeFontProvider> MakeProvider(const uint32_t pageSize = 512)
	{
		auto provider{ std::make_unique<FreeTypeFontProvider>(kAtlasBaseTexture, pageSize) };
		String path{ Paths::AssetDirectory() };
		path.Append(u8"/Fonts/NotoSansCJKjp-Regular.otf");
		if (!provider->RegisterFont(u8"Noto Sans CJK JP", 400, false, path.ToView()))
		{
			return nullptr;
		}
		return provider;
	}

#define REQUIRE_PROVIDER(provider) \
	if ((provider) == nullptr) { GTEST_SKIP() << "Engine/Assets/Fonts/NotoSansCJKjp-Regular.otf が無い"; }

	TEST(FreeTypeFontProviderTest, ShapesLatinAndJapaneseWithMetrics)
	{
		auto provider{ MakeProvider() };
		REQUIRE_PROVIDER(provider);

		UiShapedText shaped{};
		const StringView text{ u8"Hello 日本語" };
		provider->Shape(text, UiFontDesc{ .size = 16.0f }, kUiUnbounded, shaped);

		// 9 文字 = 9 グリフ(空白も配置として含む)。行は 1 つ。
		EXPECT_EQ(shaped.GlyphCount(), 9u);
		EXPECT_EQ(shaped.placements.Num(), 9u);
		ASSERT_EQ(shaped.lines.Num(), 1u);
		EXPECT_GT(shaped.size.GetX(), 60.0f);
		EXPECT_NEAR(shaped.size.GetY(), provider->GetLineHeight(UiFontDesc{ .size = 16.0f }), 0.01f);
		EXPECT_GT(shaped.lines[0].baseline, 8.0f);

		// クラスタは単調非減少で、日本語は 3 バイト刻み。
		EXPECT_EQ(shaped.clusterIndices[5], 5u);	// '空白'
		EXPECT_EQ(shaped.clusterIndices[6], 6u);	// 日
		EXPECT_EQ(shaped.clusterIndices[7], 9u);	// 本
		EXPECT_EQ(shaped.clusterIndices[8], 12u);	// 語
		// ペン位置は単調増加、送りは正。
		for (std::size_t i{ 1 }; i < shaped.placements.Num(); ++i)
		{
			EXPECT_GE(shaped.placements[i].penX, shaped.placements[i - 1].penX);
			EXPECT_GT(shaped.placements[i - 1].advance, 0.0f);
		}
		// 見える文字は UV とインク矩形を持つ。空白は空矩形。
		EXPECT_FALSE(shaped.GlyphAt(0).rect.IsEmpty());
		EXPECT_GT(shaped.GlyphAt(0).uv.Width(), 0.0f);
		EXPECT_TRUE(shaped.GlyphAt(5).rect.IsEmpty());
		// アトラスに書かれている。
		ASSERT_EQ(provider->GetAtlasPages().size(), 1u);
		EXPECT_EQ(provider->GetAtlasPages()[0].textureId, kAtlasBaseTexture);
		EXPECT_TRUE(provider->GetAtlasPages()[0].dirty);
		EXPECT_GT(provider->GetStats().glyphsRasterized, 0u);
	}

	TEST(FreeTypeFontProviderTest, WrapsAtWordsAndCjkCharacters)
	{
		auto provider{ MakeProvider() };
		REQUIRE_PROVIDER(provider);
		const UiFontDesc font{ .size = 16.0f };

		// 単語単位: "aaaa bbbb cccc" を 2 単語分の幅で折ると 2 行以上、単語の途中では折れない。
		UiShapedText shaped{};
		const StringView latin{ u8"aaaa bbbb cccc" };
		const float wordWidth{ provider->MeasureText(u8"aaaa ", font, kUiUnbounded).GetX() };
		provider->Shape(latin, font, wordWidth * 2.2f, shaped);
		ASSERT_GE(shaped.lines.Num(), 2u);
		// 2 行目の先頭は単語の先頭('b' または 'c')。
		const uint32_t secondLineStart{ shaped.clusterIndices[shaped.lines[1].firstGlyph] };
		EXPECT_TRUE(secondLineStart == 5u || secondLineStart == 10u);
		EXPECT_LE(shaped.size.GetX(), wordWidth * 2.2f + 0.5f);

		// CJK: 文字間で折れる。10 文字を 4 文字幅で折ると 3 行。
		const StringView cjk{ u8"あいうえおかきくけこ" };
		const float charWidth{ provider->MeasureText(u8"あ", font, kUiUnbounded).GetX() };
		provider->Shape(cjk, font, charWidth * 4.5f, shaped);
		EXPECT_EQ(shaped.lines.Num(), 3u);
		EXPECT_EQ(shaped.lines[0].glyphCount, 4u);

		// 禁則: 「あ。」の句点は行頭に来ない。
		const StringView kinsoku{ u8"あいう。え" };
		provider->Shape(kinsoku, font, charWidth * 3.5f, shaped);
		ASSERT_GE(shaped.lines.Num(), 2u);
		const uint32_t line2First{ shaped.clusterIndices[shaped.lines[1].firstGlyph] };
		EXPECT_NE(line2First, 9u);	// 「。」(byte 9)が行頭ではない
	}

	TEST(FreeTypeFontProviderTest, NewlineProducesLinesIncludingTrailingEmpty)
	{
		auto provider{ MakeProvider() };
		REQUIRE_PROVIDER(provider);

		UiShapedText shaped{};
		provider->Shape(u8"a\nb\n", UiFontDesc{ .size = 16.0f }, kUiUnbounded, shaped);
		ASSERT_EQ(shaped.lines.Num(), 3u);
		EXPECT_EQ(shaped.lines[0].glyphCount, 1u);
		EXPECT_EQ(shaped.lines[1].glyphCount, 1u);
		EXPECT_EQ(shaped.lines[2].glyphCount, 0u);
		EXPECT_GT(shaped.lines[2].top, shaped.lines[1].top);
		// 末尾キャレットは 3 行目。
		const UiRect caret{ UiTextCaretRect(shaped, 4, 4, 16.0f) };
		EXPECT_EQ(caret.Top(), shaped.lines[2].top);
		EXPECT_EQ(caret.Left(), 0.0f);
		EXPECT_EQ(UiTextLineOfOffset(shaped, 4, 2), 1u);
	}

	TEST(FreeTypeFontProviderTest, ShapeCacheHitsAndScaleInvalidation)
	{
		auto provider{ MakeProvider() };
		REQUIRE_PROVIDER(provider);
		const UiFontDesc font{ .size = 14.0f };

		UiShapedText first{};
		provider->Shape(u8"cached", font, 200.0f, first);
		const uint32_t rasterized{ provider->GetStats().glyphsRasterized };
		UiShapedText second{};
		provider->Shape(u8"cached", font, 200.0f, second);
		EXPECT_EQ(provider->GetStats().shapeCacheHits, 1u);
		EXPECT_EQ(provider->GetStats().glyphsRasterized, rasterized);	// グリフも再ラスタライズしない
		EXPECT_EQ(second.size, first.size);
		// 計測も同じキャッシュ。
		EXPECT_EQ(provider->MeasureText(u8"cached", font, 200.0f), first.size);
		EXPECT_EQ(provider->GetStats().shapeCacheHits, 2u);

		// スケール変更 → 世代が進み、論理サイズは(整数丸めの範囲で)保たれ、物理グリフは別に焼かれる。
		const uint32_t versionBefore{ provider->GetGlyphCacheVersion() };
		provider->SetContentScale(2.0f);
		EXPECT_NE(provider->GetGlyphCacheVersion(), versionBefore);
		UiShapedText scaled{};
		provider->Shape(u8"cached", font, 200.0f, scaled);
		EXPECT_GT(provider->GetStats().glyphsRasterized, rasterized);
		EXPECT_NEAR(scaled.size.GetY(), first.size.GetY(), 1.5f);
		EXPECT_NEAR(scaled.size.GetX(), first.size.GetX(), first.size.GetX() * 0.15f);
	}

	TEST(FreeTypeFontProviderTest, AtlasGrowsByPagesWithoutInvalidatingOldUvs)
	{
		auto provider{ MakeProvider(/*pageSize*/ 128) };
		REQUIRE_PROVIDER(provider);
		const UiFontDesc font{ .size = 24.0f };

		UiShapedText first{};
		provider->Shape(u8"A", font, kUiUnbounded, first);
		const UiRect uvBefore{ first.GlyphAt(0).uv };
		const uint32_t versionBefore{ provider->GetGlyphCacheVersion() };

		// 小さいページに大量の漢字 → ページが増える。
		UiShapedText many{};
		provider->Shape(u8"漢字圏の文字を沢山並べて頁を溢れさせる試験用文章です壱弐参肆伍陸漆捌玖拾", font, kUiUnbounded, many);
		EXPECT_GT(provider->GetAtlasPages().size(), 1u);
		// 既存グリフの UV は不変・世代も進まない(ページ追加のみ)。
		UiShapedText again{};
		provider->Shape(u8"A", font, kUiUnbounded, again);
		EXPECT_EQ(again.GlyphAt(0).uv.Left(), uvBefore.Left());
		EXPECT_EQ(provider->GetGlyphCacheVersion(), versionBefore);
		// 複数ページに跨る文字列は run が分かれ、run ごとに textureId が異なり得る。
		bool multiplePages{ false };
		for (const UiTextRun& run : many.runs)
		{
			multiplePages |= run.atlasTexture != kAtlasBaseTexture;
		}
		EXPECT_TRUE(multiplePages);
	}

	TEST(FreeTypeFontProviderTest, MissingFontFileFailsGracefully)
	{
		FreeTypeFontProvider provider{ kAtlasBaseTexture };
		EXPECT_FALSE(provider.RegisterFont(u8"Nope", 400, false, u8"Z:/does/not/exist.ttf"));
		EXPECT_FALSE(provider.HasAnyFont());
		UiShapedText shaped{};
		provider.Shape(u8"text", UiFontDesc{}, kUiUnbounded, shaped);
		EXPECT_EQ(shaped.GlyphCount(), 0u);
		EXPECT_EQ(provider.MeasureText(u8"text", UiFontDesc{}, kUiUnbounded), Vector2f{});
	}
}
