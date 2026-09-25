#include <cstddef>
#include <gtest/gtest.h>

#include "FakeFontProvider.h"
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>

#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/UiRoot.h>
#include <memory>
#include <utility>
#include <vector>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiWidgetFactoryTest, StandardWidgetsAreRegisteredByReflectedName)
	{
		// 登録名はリフレクションの型名(マークアップの type 文字列と構造的に一致する)。
		EXPECT_TRUE(UiWidgetFactory::IsRegistered(u8"UiButton"));
		EXPECT_TRUE(UiWidgetFactory::IsRegistered(u8"UiStackPanel"));
		EXPECT_FALSE(UiWidgetFactory::IsRegistered(u8"NoSuchWidget"));

		std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(u8"UiButton") };
		ASSERT_NE(widget, nullptr);
		EXPECT_NE(Cast<UiButton>(widget.get()), nullptr);	// 動的型が正しい
		EXPECT_EQ(UiWidgetFactory::Create(u8"NoSuchWidget"), nullptr);
	}

	TEST(UiSerializationTest, RoundTripPreservesTreeAndProperties)
	{
		// DSL で組んだツリーを JSON へ → 読み戻して構造とプロパティが一致する。
		auto original{ VStack().Spacing(8.0f).Margin(UiMargin{ 4.0f, 5.0f, 6.0f, 7.0f }).Children(
			Text().Content(u8"こんにちは").FontSize(28.0f).Color(LinearColor::FromSrgb(1.0f, 0.5f, 0.25f, 1.0f)),
			Button().PreferredSize(Vector2f{ 120.0f, 40.0f }).CornerRadius(9.0f).Enabled(false).Children(
				Text().Content(u8"OK").FontSize(18.0f)),
			Image().Anchors(UiAnchorPreset::Center).Tint(LinearColor::FromSrgb(0.1f, 0.2f, 0.3f, 0.4f))).Build() };

		String saveError{};
		const String json{ UiLayoutSerializer::SaveToJson(*original, true, &saveError) };
		ASSERT_FALSE(json.IsEmpty()) << reinterpret_cast<const char*>(saveError.c_str());

		String error{};
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json.ToView(), &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());

		// ルート: 型・spacing・margin。
		UiStackPanel* const stack{ Cast<UiStackPanel>(loaded.get()) };
		ASSERT_NE(stack, nullptr);
		EXPECT_FLOAT_EQ(stack->GetSpacing(), 8.0f);
		EXPECT_EQ(stack->GetLayoutParams().margin, (UiMargin{ 4.0f, 5.0f, 6.0f, 7.0f }));
		ASSERT_EQ(stack->GetChildren().size(), 3u);

		// 子1: テキスト(文字列・フォント・色)。
		UiTextBlock* const text{ Cast<UiTextBlock>(stack->GetChildren()[0]) };
		ASSERT_NE(text, nullptr);
		EXPECT_TRUE(text->GetText().Equals(u8"こんにちは"));
		EXPECT_FLOAT_EQ(text->GetFontSize(), 28.0f);
		EXPECT_EQ(text->GetColor(), (LinearColor::FromSrgb(1.0f, 0.5f, 0.25f, 1.0f)));

		// 子2: ボタン(サイズ・enabled・入れ子の子)。
		UiButton* const button{ Cast<UiButton>(stack->GetChildren()[1]) };
		ASSERT_NE(button, nullptr);
		EXPECT_EQ(button->GetPreferredSize(), (Vector2f{ 120.0f, 40.0f }));
		EXPECT_FALSE(button->IsEnabled());
		ASSERT_EQ(button->GetChildren().size(), 1u);
		EXPECT_TRUE(Cast<UiTextBlock>(button->GetChildren()[0])->GetText().Equals(u8"OK"));

		// 子3: 画像(アンカー・tint)。
		UiImage* const image{ Cast<UiImage>(stack->GetChildren()[2]) };
		ASSERT_NE(image, nullptr);
		EXPECT_EQ(image->GetLayoutParams().anchors, UiAnchors::FromPreset(UiAnchorPreset::Center));
		EXPECT_EQ(image->GetTint(), (LinearColor::FromSrgb(0.1f, 0.2f, 0.3f, 0.4f)));
	}

	TEST(UiSerializationTest, LoadedTreeLaysOutIdentically)
	{
		// 往復したツリーが、元と同じレイアウト結果を出す(=データ駆動と DSL が同じ経路)。
		const auto build{ []
		{
			return VStack().Spacing(10.0f).Children(
				Image().PreferredSize(Vector2f{ 50.0f, 20.0f }),
				Image().PreferredSize(Vector2f{ 80.0f, 30.0f })).Build();
		} };

		const auto arrangeAndGetRects{ [](std::unique_ptr<UiWidget> content, FakeFontProvider& font)
		{
			UiRoot root{};
			root.SetFontProvider(&font);
			root.SetViewportSize(Vector2f{ 200.0f, 300.0f });
			UiWidget* const raw{ content.get() };
			root.SetContent(std::move(content));
			root.UpdateLayout();
			TArray<UiRect> rects;
			for (UiWidget* const child : raw->GetChildren())
			{
				rects.Add(child->GetArrangedRect());
			}
			return rects;
		} };

		FakeFontProvider font{};
		const TArray<UiRect> expected{ arrangeAndGetRects(build(), font) };

		const String json{ UiLayoutSerializer::SaveToJson(*build()) };
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json.ToView()) };
		ASSERT_NE(loaded, nullptr);
		const TArray<UiRect> actual{ arrangeAndGetRects(std::move(loaded), font) };

		ASSERT_EQ(actual.Num(), expected.Num());
		for (std::size_t i{ 0 }; i < expected.Num(); ++i)
		{
			EXPECT_EQ(actual[i], expected[i]);
		}
	}

	TEST(UiSerializationTest, SparseJsonUsesDefaults)
	{
		// 疎な JSON(プロパティ省略)は既定値のまま=スキーマ進化に強い読み方。
		const StringView json{
			u8R"({ "type": "UiStackPanel", "properties": { "_spacing": 12.0 },
			       "children": [ { "type": "UiTextBlock", "properties": { "_text": "Hi" } } ] })" };

		String error{};
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json, &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());

		UiStackPanel* const stack{ Cast<UiStackPanel>(loaded.get()) };
		ASSERT_NE(stack, nullptr);
		EXPECT_FLOAT_EQ(stack->GetSpacing(), 12.0f);
		EXPECT_EQ(stack->GetDirection(), UiStackDirection::Vertical);	// 既定のまま

		UiTextBlock* const text{ Cast<UiTextBlock>(stack->GetChildren()[0]) };
		ASSERT_NE(text, nullptr);
		EXPECT_TRUE(text->GetText().Equals(u8"Hi"));
		EXPECT_FLOAT_EQ(text->GetFontSize(), 16.0f);	// 既定のまま
	}

	TEST(UiSerializationTest, BinaryRoundTripMatchesJson)
	{
		// cooked(タグ付きバイナリ)= シッピングが読む形式。JSON と同じ TypeInfo を消費するので
		// 同じツリー・同じプロパティが復元される(JSON パースは走らない)。
		auto original{ VStack().Spacing(6.0f).Children(
			Text().Content(u8"バイナリ").FontSize(22.0f).Color(LinearColor::FromSrgb(0.2f, 0.4f, 0.6f, 1.0f)),
			Button().PreferredSize(Vector2f{ 90.0f, 30.0f }).CornerRadius(5.0f).Enabled(false)).Build() };

		const std::vector<std::byte> cooked{ UiLayoutSerializer::SaveToBinary(*original) };
		ASSERT_FALSE(cooked.empty());
		// テキストより小さい(パース不要・数値は生バイト)。
		EXPECT_LT(cooked.size(), UiLayoutSerializer::SaveToJson(*original).Len());

		String error{};
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromBinary(
			Span<const std::byte>{ cooked.data(), cooked.size() }, &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());

		UiStackPanel* const stack{ Cast<UiStackPanel>(loaded.get()) };
		ASSERT_NE(stack, nullptr);
		EXPECT_FLOAT_EQ(stack->GetSpacing(), 6.0f);
		ASSERT_EQ(stack->GetChildren().size(), 2u);

		UiTextBlock* const text{ Cast<UiTextBlock>(stack->GetChildren()[0]) };
		ASSERT_NE(text, nullptr);
		EXPECT_TRUE(text->GetText().Equals(u8"バイナリ"));
		EXPECT_FLOAT_EQ(text->GetFontSize(), 22.0f);
		EXPECT_EQ(text->GetColor(), (LinearColor::FromSrgb(0.2f, 0.4f, 0.6f, 1.0f)));

		UiButton* const button{ Cast<UiButton>(stack->GetChildren()[1]) };
		ASSERT_NE(button, nullptr);
		EXPECT_EQ(button->GetPreferredSize(), (Vector2f{ 90.0f, 30.0f }));
		EXPECT_FALSE(button->IsEnabled());
	}

	TEST(UiSerializationTest, BinaryRejectsGarbage)
	{
		const std::byte garbage[8]{};
		String error{};
		EXPECT_EQ(UiLayoutSerializer::LoadFromBinary(Span<const std::byte>{ garbage, 8 }, &error), nullptr);
		EXPECT_FALSE(error.IsEmpty());
	}

	TEST(UiSerializationTest, UnknownTypeFails)
	{
		String error{};
		EXPECT_EQ(UiLayoutSerializer::LoadFromJson(u8R"({ "type": "NoSuchWidget" })", &error), nullptr);
		EXPECT_FALSE(error.IsEmpty());
	}
}
