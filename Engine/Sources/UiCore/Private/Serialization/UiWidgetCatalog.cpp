#include <ZnJson/JsonSerializer.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Serialization/UiWidgetCatalog.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <memory>

namespace zen::ui::UiWidgetCatalog
{
	String DescribeToJson()
	{
		JsonWriteOptions options{};
		options.pretty = false;	// 人が読むものではない(エディタが DLL 越しに受け取る)
		JsonWriter writer{ options };
		writer.BeginObject();

		writer.BeginField(u8"version");
		writer.WriteInt64(kVersion);
		writer.EndField();

		writer.BeginField(u8"widgets");
		writer.BeginArray();
		for (const String& typeName : UiWidgetFactory::RegisteredTypes())
		{
			const std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(typeName.ToView()) };
			if (widget == nullptr)
			{
				continue;
			}

			writer.BeginObject();

			writer.BeginField(u8"type");
			writer.WriteString(typeName.ToView());
			writer.EndField();

			if (const char8_t* const palette{ UiWidgetFactory::GetPalettePath(typeName.ToView()) })
			{
				writer.BeginField(u8"palette");
				writer.WriteString(StringView{ palette });
				writer.EndField();
			}

			const uint32_t maxChildren{ widget->GetMaxDataChildren() };
			writer.BeginField(u8"maxChildren");
			writer.WriteInt64(maxChildren == kUiUnlimitedChildren ? -1 : static_cast<int64_t>(maxChildren));
			writer.EndField();

			// パレットから置いたときの初期値 = ApplyDesignerDefaults を適用した 1 ノードのマークアップ(エディタは
			// これを新しいノードの値にする。C# に初期値の表を作らない)。
			{
				const std::unique_ptr<UiWidget> designed{ UiWidgetFactory::Create(typeName.ToView()) };
				designed->ApplyDesignerDefaults();
				const String templateMarkup{ UiLayoutSerializer::SaveToJson(*designed, false, nullptr) };
				if (!templateMarkup.IsEmpty())
				{
					writer.BeginField(u8"template");
					writer.WriteString(templateMarkup.ToView());
					writer.EndField();
				}
			}

			const UiSlotFields slotFields{ widget->GetChildSlotFields() };
			writer.BeginField(u8"slotFields");
			writer.BeginArray();
			for (const UiSlotFieldName& entry : kUiSlotFieldNames)
			{
				if (HasAnySlotField(slotFields, entry.bit))
				{
					writer.WriteString(StringView{ entry.fieldName });
				}
			}
			writer.EndArray();
			writer.EndField();

			writer.EndObject();
		}
		writer.EndArray();
		writer.EndField();

		writer.EndObject();

		JsonResult result{ writer.Finish() };
		return result.success ? std::move(result.text) : String{};
	}
}
