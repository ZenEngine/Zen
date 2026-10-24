#include <gtest/gtest.h>

#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Serialization/UiWidgetCatalog.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <memory>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	[[nodiscard]] std::unique_ptr<UiWidget> Make(const char8_t* typeName)
	{
		std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(StringView{ typeName }) };
		EXPECT_NE(widget, nullptr) << reinterpret_cast<const char*>(typeName);
		return widget;
	}

	TEST(UiWidgetCatalogTest, SlotFieldNamesAreReflectedLayoutParamsFields)
	{
		// 対応表の名前がずれると、エディタの Slot 欄から行が黙って消える。
		// UiLayoutParams の TypeInfo は UiWidget::_layoutParams の型から引く(値型の StaticTypeInfo は
		// DLL 構成でエクスポートされていない)。
		const TypeInfo* params{ nullptr };
		for (const ReflectedField& field : UiWidget::StaticTypeInfo().GetFields())
		{
			if (StringView{ field.name } == StringView{ u8"_layoutParams" })
			{
				params = field.type.structType;
			}
		}
		ASSERT_NE(params, nullptr);
		for (const UiSlotFieldName& entry : kUiSlotFieldNames)
		{
			bool found{ false };
			for (const ReflectedField& field : params->GetFields())
			{
				found = found || StringView{ field.name } == StringView{ entry.fieldName };
			}
			EXPECT_TRUE(found) << reinterpret_cast<const char*>(entry.fieldName);
		}
	}

	TEST(UiWidgetCatalogTest, RegisteredNameIsTheCreatedWidgetsOwnTypeName)
	{
		// ZNCLASS/ZEN_REFLECT_BODY を付け忘れた型は基底の StaticTypeInfo を拾い、基底名で登録される
		// (UiViewportSlot が "UiWidget" として登録されていた)。登録名 = 生成物の動的型名を全型で縛る。
		for (const String& typeName : UiWidgetFactory::RegisteredTypes())
		{
			const std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(typeName.ToView()) };
			ASSERT_NE(widget, nullptr);
			EXPECT_EQ(StringView{ widget->GetTypeInfo().GetName() }, typeName.ToView())
				<< reinterpret_cast<const char*>(typeName.c_str());
		}
		EXPECT_FALSE(UiWidgetFactory::IsRegistered(StringView{ u8"UiWidget" }));
		EXPECT_TRUE(UiWidgetFactory::IsRegistered(StringView{ u8"UiViewportSlot" }));
	}

	TEST(UiWidgetCatalogTest, ChildCapacityAgreesWithAcceptsChildren)
	{
		for (const String& typeName : UiWidgetFactory::RegisteredTypes())
		{
			const std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(typeName.ToView()) };
			ASSERT_NE(widget, nullptr) << reinterpret_cast<const char*>(typeName.c_str());
			EXPECT_EQ(widget->GetMaxDataChildren() > 0, widget->AcceptsChildren())
				<< reinterpret_cast<const char*>(typeName.c_str());
			// 子を持てない型が子の配置パラメータを申告するのは矛盾。
			if (!widget->AcceptsChildren())
			{
				EXPECT_EQ(widget->GetChildSlotFields(), UiSlotFields::None) << reinterpret_cast<const char*>(typeName.c_str());
			}
		}
	}

	TEST(UiWidgetCatalogTest, PanelsDeclareTheSlotFieldsTheyArrangeWith)
	{
		EXPECT_EQ(Make(u8"UiOverlay")->GetChildSlotFields(),
			UiSlotFields::Margin | UiSlotFields::Anchors | UiSlotFields::AnchorOffset);
		// ボタンの中身はアンカーではなく「中身の margin + 左右 / 上下の揃え」。
		EXPECT_EQ(Make(u8"UiButton")->GetChildSlotFields(),
			UiSlotFields::Margin | UiSlotFields::HorizontalAlignment | UiSlotFields::VerticalAlignment);
		EXPECT_EQ(Make(u8"UiStackPanel")->GetChildSlotFields(),
			UiSlotFields::Margin | UiSlotFields::CrossAlignment | UiSlotFields::FlexGrow);
		EXPECT_EQ(Make(u8"UiGrid")->GetChildSlotFields(),
			UiSlotFields::Margin | UiSlotFields::GridCell | UiSlotFields::CrossAlignment);
		EXPECT_EQ(Make(u8"UiDockPanel")->GetChildSlotFields(), UiSlotFields::Margin | UiSlotFields::Dock);
		EXPECT_EQ(Make(u8"UiScrollBox")->GetChildSlotFields(), UiSlotFields::None);

		EXPECT_EQ(Make(u8"UiScrollBox")->GetMaxDataChildren(), 1u);
		EXPECT_EQ(Make(u8"UiShow")->GetMaxDataChildren(), 1u);
		EXPECT_EQ(Make(u8"UiSplitter")->GetMaxDataChildren(), 2u);
		EXPECT_EQ(Make(u8"UiButton")->GetMaxDataChildren(), 1u);	// UMG の UButton と同じ = 中身は 1 つ
		EXPECT_EQ(Make(u8"UiStackPanel")->GetMaxDataChildren(), kUiUnlimitedChildren);
		EXPECT_EQ(Make(u8"UiTextBlock")->GetMaxDataChildren(), 0u);
	}

	TEST(UiWidgetCatalogTest, PalettePathsAreCategoryAndName)
	{
		int paletteCount{ 0 };
		for (const String& typeName : UiWidgetFactory::RegisteredTypes())
		{
			const char8_t* const palette{ UiWidgetFactory::GetPalettePath(typeName.ToView()) };
			if (palette == nullptr)
			{
				continue;
			}
			++paletteCount;
			const StringView path{ palette };
			EXPECT_TRUE(path.Contains(StringView{ u8"/" })) << reinterpret_cast<const char*>(palette);
			EXPECT_FALSE(path.Contains(StringView{ u8"//" })) << reinterpret_cast<const char*>(palette);
			EXPECT_NE(path[0], u8'/') << reinterpret_cast<const char*>(palette);
			EXPECT_NE(path[path.size() - 1], u8'/') << reinterpret_cast<const char*>(palette);
		}
		EXPECT_GT(paletteCount, 0);
		// 内部部品はパレット外(マークアップには書ける)。
		EXPECT_EQ(UiWidgetFactory::GetPalettePath(StringView{ u8"UiMenuItem" }), nullptr);
		EXPECT_TRUE(UiWidgetFactory::IsRegistered(StringView{ u8"UiMenuItem" }));
	}

	TEST(UiWidgetCatalogTest, LoaderRejectsMoreChildrenThanTheWidgetTakes)
	{
		// ScrollBox は単一子(SetChild)。以前は 2 つ目が黙って 1 つ目を置き換えていた。
		const StringView two{ u8R"({ "type": "UiScrollBox", "properties": {}, "children": [
			{ "type": "UiTextBlock", "properties": {} }, { "type": "UiTextBlock", "properties": {} } ] })" };
		String error{};
		EXPECT_EQ(UiLayoutSerializer::LoadFromJson(two, &error), nullptr);
		EXPECT_TRUE(error.ToView().Contains(StringView{ u8"UiScrollBox" }));

		const StringView one{ u8R"({ "type": "UiScrollBox", "properties": {}, "children": [
			{ "type": "UiTextBlock", "properties": {} } ] })" };
		EXPECT_NE(UiLayoutSerializer::LoadFromJson(one, &error), nullptr);
	}

	TEST(UiWidgetCatalogTest, DescribeListsEveryRegisteredTypeWithItsAnswers)
	{
		const String json{ UiWidgetCatalog::DescribeToJson() };
		ASSERT_FALSE(json.IsEmpty());
		const StringView text{ json.ToView() };
		EXPECT_TRUE(text.Contains(StringView{ u8"\"version\":1" }));
		for (const String& typeName : UiWidgetFactory::RegisteredTypes())
		{
			EXPECT_TRUE(text.Contains((String{ u8"\"type\":\"" } + typeName + String{ u8"\"" }).ToView()))
				<< reinterpret_cast<const char*>(typeName.c_str());
		}
		EXPECT_TRUE(text.Contains(StringView{ u8"\"palette\":\"Layout/Grid\"" }));
		EXPECT_TRUE(text.Contains(StringView{ u8"\"gridRowSpan\"" }));
		EXPECT_TRUE(text.Contains(StringView{ u8"\"maxChildren\":-1" }));
	}

	TEST(UiWidgetCatalogTest, DesignerDefaultsMakePaletteWidgetsVisible)
	{
		// パレットから置いた直後に大きさ 0 / 空文字で何も映らない、を起こさない(UMG と同じ)。
		std::unique_ptr<UiWidget> button{ UiWidgetFactory::Create(StringView{ u8"UiButton" }) };
		button->ApplyDesignerDefaults();
		EXPECT_GT(button->GetPreferredSize().GetX(), 0.0f);
		std::unique_ptr<UiWidget> text{ UiWidgetFactory::Create(StringView{ u8"UiTextBlock" }) };
		text->ApplyDesignerDefaults();
		const String textJson{ UiLayoutSerializer::SaveToJson(*text, false, nullptr) };
		EXPECT_TRUE(textJson.ToView().Contains(StringView{ u8"\"Text\"" }));

		// カタログのテンプレートはすべてマークアップとして読める(エディタがそのまま新しいノードの値にする)。
		const String json{ UiWidgetCatalog::DescribeToJson() };
		EXPECT_TRUE(json.ToView().Contains(StringView{ u8"\"template\":" }));
		for (const String& typeName : UiWidgetFactory::RegisteredTypes())
		{
			std::unique_ptr<UiWidget> designed{ UiWidgetFactory::Create(typeName.ToView()) };
			designed->ApplyDesignerDefaults();
			const String markup{ UiLayoutSerializer::SaveToJson(*designed, false, nullptr) };
			String error{};
			EXPECT_NE(UiLayoutSerializer::LoadFromJson(markup.ToView(), &error), nullptr)
				<< reinterpret_cast<const char*>(typeName.c_str()) << ": " << reinterpret_cast<const char*>(error.c_str());
		}
	}
}
