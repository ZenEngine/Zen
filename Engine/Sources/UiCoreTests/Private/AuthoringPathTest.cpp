#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Serialization/UiAuthoringPath.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/UiRoot.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	[[nodiscard]] String PathText(const UiWidget& root, const UiWidget& widget)
	{
		TArray<uint32_t> path{};
		EXPECT_TRUE(UiAuthoringPath::PathOf(root, widget, path));
		return UiAuthoringPath::ToString(Span<const uint32_t>{ path.GetData(), path.Num() });
	}

	TEST(UiAuthoringPathTest, DataChildrenExcludeInternalParts)
	{
		auto content{ Text().Content(u8"body").Build() };
		UiWidget* const contentPtr{ content.get() };
		auto scroll{ ScrollBox().Children(std::move(content)).Build() };
		// GetChildren にはスクロールバーも居るが、マークアップのノードはコンテンツだけ。
		EXPECT_EQ(scroll->GetChildren().size(), 2u);
		ASSERT_EQ(scroll->GetDataChildren().size(), 1u);
		EXPECT_EQ(scroll->GetDataChildren()[0], contentPtr);

		auto tabs{ TabControl().Tab(u8"A", Overlay()).Tab(u8"B", Overlay()).Build() };
		EXPECT_EQ(tabs->GetDataChildren().size(), 2u); // 見出し帯は内部部品
	}

	TEST(UiAuthoringPathTest, SavedScrollBoxAndTabsRoundTrip)
	{
		// 以前は GetChildren を書いていたので、スクロールバー/見出し帯が子として保存され、読み戻しで壊れた。
		auto tree{ Overlay().Children(
			ScrollBox().Children(Text().Content(u8"body")),
			TabControl().Tab(u8"A", Overlay()).Tab(u8"B", Text().Content(u8"page"))).Build() };
		String error{};
		const String json{ UiLayoutSerializer::SaveToJson(*tree, false, &error) };
		ASSERT_FALSE(json.IsEmpty());
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json.ToView(), &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());
		ASSERT_EQ(loaded->GetDataChildren().size(), 2u);
		EXPECT_EQ(loaded->GetDataChildren()[0]->GetDataChildren().size(), 1u);
		EXPECT_EQ(loaded->GetDataChildren()[1]->GetDataChildren().size(), 2u);
	}

	TEST(UiAuthoringPathTest, PickReturnsDeepestShownDataNode_AndPathRoundTrips)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });

		auto first{ Overlay().PreferredSize(Vector2f{ 100.0f, 40.0f }).Build() };
		auto second{ Overlay().PreferredSize(Vector2f{ 100.0f, 40.0f }).Build() };
		auto hidden{ Overlay().PreferredSize(Vector2f{ 100.0f, 40.0f }).Build() };
		UiWidget* const secondPtr{ second.get() };
		hidden->SetVisibility(UiVisibility::Collapsed);
		auto stack{ VStack().Anchors(UiAnchorPreset::TopLeft).Children(std::move(first), std::move(second), std::move(hidden)).Build() };
		UiWidget* const stackPtr{ stack.get() };
		auto content{ Overlay().Anchors(UiAnchorPreset::Fill).Children(std::move(stack)).Build() };
		UiWidget* const contentPtr{ content.get() };
		root.SetContent(std::move(content));
		root.UpdateLayout();

		// 2 つ目(y=40..80)。StackPanel は既定で自分のヒットを持たないが、デザイン時の選択では選べる。
		EXPECT_EQ(UiAuthoringPath::PickAt(*contentPtr, Vector2f{ 10.0f, 50.0f }), secondPtr);
		EXPECT_EQ(PathText(*contentPtr, *secondPtr), String{ u8"0/1" });
		EXPECT_EQ(UiAuthoringPath::PickAt(*contentPtr, Vector2f{ 300.0f, 250.0f }), contentPtr); // 何も無い所 = ルート
		EXPECT_EQ(PathText(*contentPtr, *contentPtr), String{});
		EXPECT_EQ(UiAuthoringPath::PickAt(*contentPtr, Vector2f{ 500.0f, 10.0f }), nullptr);

		TArray<uint32_t> path{};
		ASSERT_TRUE(UiAuthoringPath::Parse(StringView{ u8"0/1" }, path));
		EXPECT_EQ(UiAuthoringPath::Resolve(*contentPtr, Span<const uint32_t>{ path.GetData(), path.Num() }), secondPtr);
		ASSERT_TRUE(UiAuthoringPath::Parse(StringView{ u8"0" }, path));
		EXPECT_EQ(UiAuthoringPath::Resolve(*contentPtr, Span<const uint32_t>{ path.GetData(), path.Num() }), stackPtr);
		ASSERT_TRUE(UiAuthoringPath::Parse(StringView{ u8"0/9" }, path));
		EXPECT_EQ(UiAuthoringPath::Resolve(*contentPtr, Span<const uint32_t>{ path.GetData(), path.Num() }), nullptr);
		EXPECT_FALSE(UiAuthoringPath::Parse(StringView{ u8"0//1" }, path));
		EXPECT_FALSE(UiAuthoringPath::Parse(StringView{ u8"a" }, path));
		EXPECT_TRUE(UiAuthoringPath::Parse(StringView{}, path));
		EXPECT_EQ(path.Num(), 0u);
	}

	TEST(UiAuthoringPathTest, LayoutInsetShrinksTheArea_AndMovedOffsetIsPickable)
	{
		// デザイン時のキャンバス: レイヤーは窓より一回り小さい矩形に並び、余白へはみ出した部品も掴める。
		UiRoot root;
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		root.SetLayoutInset(UiMargin{ 50.0f });
		auto box{ Overlay().PreferredSize(Vector2f{ 40.0f, 20.0f }).Build() };
		UiWidget* const boxPtr{ box.get() };
		auto content{ Overlay().Anchors(UiAnchorPreset::Fill).Children(std::move(box)).Build() };
		UiWidget* const contentPtr{ content.get() };
		root.SetContent(std::move(content));
		root.UpdateLayout();

		EXPECT_EQ(root.GetLayoutRect().Left(), 50.0f);
		EXPECT_EQ(root.GetLayoutRect().Width(), 300.0f);
		EXPECT_EQ(contentPtr->GetArrangedRect().Left(), 50.0f);
		EXPECT_EQ(contentPtr->GetArrangedRect().Height(), 200.0f);
		EXPECT_EQ(boxPtr->GetArrangedRect().Top(), 50.0f);

		// ドラッグ移動 = anchorOffset。配置領域の外(余白)へ出ても矩形はそこにあり、ピックで選べる。
		boxPtr->SetAnchorOffset(Vector2f{ -30.0f, -30.0f });
		root.UpdateLayout();
		EXPECT_EQ(boxPtr->GetArrangedRect().Left(), 20.0f);
		EXPECT_EQ(UiAuthoringPath::PickAt(*contentPtr, Vector2f{ 30.0f, 25.0f }), boxPtr);

		root.SetLayoutInset(UiMargin{});
		root.UpdateLayout();
		EXPECT_EQ(contentPtr->GetArrangedRect().Width(), 400.0f); // 既定 = 全面
	}
}
