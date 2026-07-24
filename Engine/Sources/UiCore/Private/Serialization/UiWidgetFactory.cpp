#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiSlider.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <memory>

namespace zen::ui::UiWidgetFactory
{
	namespace
	{
		struct Entry final
		{
			String name;
			CreateFn create;
		};

		/** 生成関数のレジストリ(静的初期化順に依存しないよう関数内 static)。 */
		[[nodiscard]] TArray<Entry>& Entries()
		{
			static TArray<Entry> entries;
			return entries;
		}

		/** 型名の一覧(RegisteredTypes が Span を返せるよう別配列で保持)。 */
		[[nodiscard]] TArray<String>& Names()
		{
			static TArray<String> names;
			return names;
		}
	}

	void Register(const StringView typeName, const CreateFn create)
	{
		for (const Entry& entry : Entries())
		{
			if (entry.name.Equals(typeName))
			{
				return;	// 二重登録(モジュール再ロード等)は先勝ち
			}
		}
		Entries().Add(Entry{ String{ typeName }, create });
		Names().Add(String{ typeName });
	}

	std::unique_ptr<UiWidget> Create(const StringView typeName)
	{
		for (const Entry& entry : Entries())
		{
			if (entry.name.Equals(typeName))
			{
				return entry.create();
			}
		}
		return nullptr;
	}

	bool IsRegistered(const StringView typeName)
	{
		for (const Entry& entry : Entries())
		{
			if (entry.name.Equals(typeName))
			{
				return true;
			}
		}
		return false;
	}

	Span<const String> RegisteredTypes()
	{
		return Span<const String>{ Names().GetData(), Names().Num() };
	}
}

// 標準ウィジェットの自己登録(名前はリフレクションの型名と一致させること)。
ZEN_UI_REGISTER_WIDGET(zen::ui::UiOverlay)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiStackPanel)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiTextBlock)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiImage)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiButton)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiProgressBar)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiCheckBox)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiSlider)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiScrollBox)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiShow)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiViewportSlot)
