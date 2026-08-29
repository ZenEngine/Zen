#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiCacheLayer.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiSlider.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/Widgets/UiComboBox.h>
#include <ZnUiCore/Widgets/UiDropZone.h>
#include <ZnUiCore/Widgets/UiLayoutPanels.h>
#include <ZnUiCore/Widgets/UiListView.h>
#include <ZnUiCore/Widgets/UiTreeView.h>
#include <ZnUiCore/Widgets/UiMenu.h>
#include <ZnUiCore/Widgets/UiScrollBar.h>
#include <ZnUiCore/Widgets/UiSplitter.h>
#include <ZnUiCore/Widgets/UiTabControl.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <ZnUiCore/Widgets/UiTextBox.h>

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
ZEN_UI_REGISTER_WIDGET(zen::ui::UiCacheLayer)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiStackPanel)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiTextBlock)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiImage)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiButton)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiProgressBar)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiCheckBox)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiSlider)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiScrollBox)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiShow)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiTextBox)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiPopup)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiToolTip)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenu)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuItem)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuSeparator)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuBar)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuBarItem)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiScrollBar)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiGrid)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiDockPanel)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiWrapPanel)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiSplitter)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiTabControl)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiListView)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiTreeView)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiComboBox)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiDropZone)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiCommandScope)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiViewportSlot)
