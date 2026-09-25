#include "FakeFontProvider.h"

#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	struct Fixture final
	{
		FakeFontProvider font;
		UiRoot root;

		Fixture()
		{
			root.SetFontProvider(&font);
			root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		}

		void Set(std::unique_ptr<UiWidget> content)
		{
			root.SetContent(std::move(content));
			root.UpdateLayout();
		}
	};

	TEST(UiContentWidgetTest, ContentIsOwnedOnceAndIsTheOnlyDataChild)
	{
		auto button{ std::make_unique<UiButton>() };
		EXPECT_EQ(button->GetContent(), nullptr);
		EXPECT_TRUE(button->GetDataChildren().empty());

		button->SetContent(nullptr);	// nullptr = 未設定のまま(消す操作ではない)
		EXPECT_EQ(button->GetContent(), nullptr);

		auto text{ Text().Content(u8"OK").Build() };
		UiWidget* const textPtr{ text.get() };
		button->SetContent(std::move(text));
		EXPECT_EQ(button->GetContent(), textPtr);
		EXPECT_EQ(textPtr->GetParent(), button.get());
		ASSERT_EQ(button->GetDataChildren().size(), 1u);
		EXPECT_EQ(button->GetDataChildren()[0], textPtr);
		EXPECT_EQ(button->GetMaxDataChildren(), 1u);
		EXPECT_EQ(button->GetChildSlotFields(), UiAlignedContent::kSlotFields);	// 中身の margin + 揃え(アンカーは無い)
	}

	TEST(UiContentWidgetTest, ButtonCentersItsContentByDefault_AndSizesToItPlusMargin)
	{
		Fixture f;
		auto text{ Text().Content(u8"OK").Margin(UiMargin{ 12.0f, 4.0f, 12.0f, 4.0f }).Build() };
		UiWidget* const textPtr{ text.get() };
		auto button{ Button().Anchors(UiAnchorPreset::TopLeft).Children(std::move(text)).Build() };
		UiWidget* const buttonPtr{ button.get() };
		f.Set(Overlay().Children(std::move(button)).Build());

		// ボタンの大きさ = 中身の望むサイズ + 中身の margin(以前の Overlay 継承と同じ)。
		const UiRect textRect{ textPtr->GetArrangedRect() };
		const UiRect buttonRect{ buttonPtr->GetArrangedRect() };
		EXPECT_FLOAT_EQ(buttonRect.Width(), textRect.Width() + 24.0f);
		EXPECT_FLOAT_EQ(buttonRect.Height(), textRect.Height() + 8.0f);
		// 既定の揃え = 中央。
		EXPECT_FLOAT_EQ(textRect.Left() - buttonRect.Left(), 12.0f);
		EXPECT_FLOAT_EQ(textRect.Top() - buttonRect.Top(), 4.0f);
	}

	TEST(UiContentWidgetTest, AlignmentPlacesContentInsideAFixedSizeButton)
	{
		Fixture f;
		auto start{ Overlay().PreferredSize(Vector2f{ 20.0f, 10.0f }).HorizontalAlignment(UiAlignment::Start)
			.VerticalAlignment(UiAlignment::End).Build() };
		UiWidget* const startPtr{ start.get() };
		auto startButton{ Button().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 100.0f, 40.0f })
			.Children(std::move(start)).Build() };
		auto stretch{ Overlay().Margin(UiMargin{ 5.0f, 5.0f, 5.0f, 5.0f }).HorizontalAlignment(UiAlignment::Stretch)
			.VerticalAlignment(UiAlignment::Stretch).Build() };
		UiWidget* const stretchPtr{ stretch.get() };
		auto stretchButton{ Button().Anchors(UiAnchorPreset::TopLeft).AnchorOffset(Vector2f{ 0.0f, 100.0f })
			.PreferredSize(Vector2f{ 100.0f, 40.0f }).Children(std::move(stretch)).Build() };
		f.Set(Overlay().Children(std::move(startButton), std::move(stretchButton)).Build());

		EXPECT_EQ(startPtr->GetArrangedRect(), (UiRect{ 0.0f, 30.0f, 20.0f, 10.0f }));	// 左・下
		EXPECT_EQ(stretchPtr->GetArrangedRect(), (UiRect{ 5.0f, 105.0f, 90.0f, 30.0f }));	// margin 内いっぱい
	}

	TEST(UiContentWidgetTest, MarkupRoundTripsTheContentAndItsAlignment_AndRejectsASecondChild)
	{
		auto tree{ Button().Children(Text().Content(u8"Go").HorizontalAlignment(UiAlignment::End)).Build() };
		String error{};
		const String json{ UiLayoutSerializer::SaveToJson(*tree, false, &error) };
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json.ToView(), &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());
		const UiButton* const button{ Cast<UiButton>(loaded.get()) };
		ASSERT_NE(button, nullptr);
		ASSERT_NE(button->GetContent(), nullptr);
		EXPECT_EQ(button->GetContent()->GetLayoutParams().horizontalAlignment, UiAlignment::End);
		EXPECT_EQ(button->GetContent()->GetLayoutParams().verticalAlignment, UiAlignment::Center);

		// 外部データの不正は assert ではなく入力検証のエラー(置き換えない)。
		const StringView two{ u8R"({ "type": "UiButton", "properties": {}, "children": [
			{ "type": "UiTextBlock", "properties": {} }, { "type": "UiTextBlock", "properties": {} } ] })" };
		EXPECT_EQ(UiLayoutSerializer::LoadFromJson(two, &error), nullptr);
		EXPECT_TRUE(error.ToView().Contains(StringView{ u8"UiButton" }));
	}

	/** 計測で受け取った制約の上限を覚えるだけの部品。 */
	class ConstraintProbe final : public UiWidget
	{
	public:
		Vector2f lastMax{ -1.0f, -1.0f };

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override
		{
			lastMax = constraints.max;
			return Vector2f{};
		}
	};

	TEST(UiContentWidgetTest, MarginLargerThanTheSpaceMeasuresWithZeroNotNegative)
	{
		// 幅 20 に左右 15 ずつ: 中身の上限は -10 ではなく 0(配置の Deflate と同じ補正)。
		ConstraintProbe probe;
		probe.SetMargin(UiMargin{ 15.0f });
		const Vector2f size{ UiAlignedContent::Measure(&probe, UiConstraints::Loose(Vector2f{ 20.0f, 20.0f })) };
		EXPECT_EQ(probe.lastMax.GetX(), 0.0f);
		EXPECT_EQ(probe.lastMax.GetY(), 0.0f);
		EXPECT_EQ(size.GetX(), 30.0f);	// 望むサイズ = 中身 0 + margin
	}

	TEST(UiContentWidgetTest, HiddenShowStillSavesItsChild)
	{
		// 描画・ヒット用の列挙は表示中だけ。保存(データの子)は表示状態に依らない。
		auto show{ std::make_unique<UiShow>() };
		show->SetContent(Text().Content(u8"hidden body").Build());
		ASSERT_FALSE(show->IsShown());
		EXPECT_TRUE(show->GetChildren().empty());
		EXPECT_EQ(show->GetDataChildren().size(), 1u);

		auto tree{ Overlay().Children(std::move(show)).Build() };
		String error{};
		const String json{ UiLayoutSerializer::SaveToJson(*tree, false, &error) };
		ASSERT_FALSE(json.IsEmpty()) << reinterpret_cast<const char*>(error.c_str());
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json.ToView(), &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());
		ASSERT_EQ(loaded->GetDataChildren().size(), 1u);
		EXPECT_EQ(loaded->GetDataChildren()[0]->GetDataChildren().size(), 1u);
	}

	TEST(UiContentWidgetTest, ScrollBoxOwnsContentInTheBase_AndListsItsBarAsAnInternalPart)
	{
		// 中身は UiContentWidget が単独で所有、スクロールバーは別メンバ。列挙はそれらをつないで見せる。
		auto empty{ ScrollBox().Build() };
		ASSERT_EQ(empty->GetChildren().size(), 1u);	// バーだけ
		EXPECT_EQ(empty->GetChildren()[0], &empty->GetScrollBar());
		EXPECT_TRUE(empty->GetDataChildren().empty());

		auto body{ Text().Content(u8"body").Build() };
		UiWidget* const bodyPtr{ body.get() };
		auto scroll{ ScrollBox().Children(std::move(body)).Build() };
		EXPECT_EQ(scroll->GetContent(), bodyPtr);
		ASSERT_EQ(scroll->GetChildren().size(), 2u);
		EXPECT_EQ(scroll->GetChildren()[0], bodyPtr);				// 中身が先
		EXPECT_EQ(scroll->GetChildren()[1], &scroll->GetScrollBar());	// バーが手前
		ASSERT_EQ(scroll->GetDataChildren().size(), 1u);
		EXPECT_EQ(scroll->GetDataChildren()[0], bodyPtr);
		EXPECT_EQ(bodyPtr->GetParent(), scroll.get());

		std::size_t visited{ 0 };
		for (UiWidget* const child : scroll->GetChildren())
		{
			EXPECT_NE(child, nullptr);
			++visited;
		}
		EXPECT_EQ(visited, 2u);
	}

	TEST(UiContentWidgetTest, ChildListJoinsSegmentsAndSkipsAnEmptyMember)
	{
		std::unique_ptr<UiWidget> none{};
		std::unique_ptr<UiWidget> single{ Overlay().Build() };
		TArray<std::unique_ptr<UiWidget>> many{};
		many.Add(Overlay().Build());
		many.Add(Overlay().Build());

		const UiChildList list{ UiChildList::Of(none)
			.Then(UiChildList{ UiChildList::Segment{ many.GetData(), many.Num() } })
			.Then(UiChildList::Of(single)) };
		ASSERT_EQ(list.size(), 3u);
		EXPECT_EQ(list[0], many[0].get());
		EXPECT_EQ(list[1], many[1].get());
		EXPECT_EQ(list[2], single.get());
		std::size_t visited{ 0 };
		for (UiWidget* const child : list)
		{
			EXPECT_EQ(child, list[visited]);
			++visited;
		}
		EXPECT_EQ(visited, 3u);
		EXPECT_TRUE(UiChildList::Of(none).empty());
		EXPECT_TRUE(UiChildList{}.empty());
	}

	TEST(UiContentWidgetTest, ShowOwnsItsContentInTheBase_AndKeepsItsOwnLifetime)
	{
		// 所有は UiContentWidget、寿命(表示中だけ列挙・マウント)は UiShow。
		Fixture f;
		auto body{ Overlay().PreferredSize(Vector2f{ 50.0f, 20.0f }).Build() };
		UiWidget* const bodyPtr{ body.get() };
		auto show{ std::make_unique<UiShow>() };
		UiShow* const showPtr{ show.get() };
		show->SetContent(std::move(body));
		EXPECT_EQ(showPtr->GetContent(), bodyPtr);
		EXPECT_EQ(showPtr->GetMaxDataChildren(), 1u);
		f.Set(Overlay().Anchors(UiAnchorPreset::Fill).Children(std::move(show)).Build());

		EXPECT_FALSE(bodyPtr->IsMounted());				// 非表示 = マウントしない・列挙しない
		EXPECT_TRUE(showPtr->GetChildren().empty());
		EXPECT_EQ(showPtr->GetDataChildren().size(), 1u);	// 保存対象は常に中身

		showPtr->SetShown(true);
		EXPECT_TRUE(bodyPtr->IsMounted());
		ASSERT_EQ(showPtr->GetChildren().size(), 1u);
		EXPECT_EQ(showPtr->GetChildren()[0], bodyPtr);

		showPtr->SetShown(false);
		EXPECT_FALSE(bodyPtr->IsMounted());
		EXPECT_TRUE(showPtr->GetChildren().empty());
	}

	TEST(UiContentWidgetTest, ShowMarginLargerThanTheSpaceMeasuresWithZeroNotNegative)
	{
		Fixture f;
		auto probe{ std::make_unique<ConstraintProbe>() };
		ConstraintProbe* const probePtr{ probe.get() };
		probe->SetMargin(UiMargin{ 15.0f });
		auto show{ std::make_unique<UiShow>() };
		UiShow* const showPtr{ show.get() };
		show->SetContent(std::move(probe));
		f.Set(Overlay().Anchors(UiAnchorPreset::Fill).Children(std::move(show)).Build());
		showPtr->SetShown(true);
		(void)showPtr->Measure(UiConstraints::Loose(Vector2f{ 20.0f, 20.0f }));
		EXPECT_EQ(probePtr->lastMax.GetX(), 0.0f);
		EXPECT_EQ(probePtr->lastMax.GetY(), 0.0f);
	}
}
