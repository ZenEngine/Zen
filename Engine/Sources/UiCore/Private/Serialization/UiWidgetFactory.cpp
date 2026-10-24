#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiCacheLayer.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiScreen.h>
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
			const char8_t* palettePath;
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

	void Register(const StringView typeName, const CreateFn create, const char8_t* const palettePath)
	{
		for (const Entry& entry : Entries())
		{
			if (entry.name.Equals(typeName))
			{
				return;	// 二重登録(モジュール再ロード等)は先勝ち
			}
		}
		Entries().Add(Entry{ String{ typeName }, create, palettePath });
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

	const char8_t* GetPalettePath(const StringView typeName)
	{
		for (const Entry& entry : Entries())
		{
			if (entry.name.Equals(typeName))
			{
				return entry.palettePath;
			}
		}
		return nullptr;
	}
}

// 標準ウィジェットの自己登録(名前はリフレクションの型名と一致させること)。
// パレットに出すのは、マークアップだけで意味を持つ型。コードから中身を与える前提の型
// (リスト/ツリー/コンボ=アダプタ、メニュー系=コマンド、ポップアップ/ツールチップ=ホスト管理)は
// バインドが入るまでパレット外(マークアップには書ける)。
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiScreen, u8"Layout/Screen")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiOverlay, u8"Layout/Overlay")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiCacheLayer, u8"Layout/Cache Layer")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiStackPanel, u8"Layout/Stack Panel")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiTextBlock, u8"Common/Text")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiImage, u8"Common/Image")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiButton, u8"Common/Button")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiProgressBar, u8"Common/Progress Bar")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiCheckBox, u8"Common/Check Box")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiSlider, u8"Common/Slider")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiScrollBox, u8"Layout/Scroll Box")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiShow, u8"Advanced/Show")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiTextBox, u8"Common/Text Box")
ZEN_UI_REGISTER_WIDGET(zen::ui::UiPopup)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiToolTip)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenu)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuItem)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuSeparator)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuBar)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiMenuBarItem)
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiScrollBar, u8"Advanced/Scroll Bar")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiGrid, u8"Layout/Grid")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiDockPanel, u8"Layout/Dock Panel")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiWrapPanel, u8"Layout/Wrap Panel")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiSplitter, u8"Layout/Splitter")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiTabControl, u8"Layout/Tab Control")
ZEN_UI_REGISTER_WIDGET(zen::ui::UiListView)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiTreeView)
ZEN_UI_REGISTER_WIDGET(zen::ui::UiComboBox)
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiDropZone, u8"Advanced/Drop Zone")
ZEN_UI_REGISTER_WIDGET_PALETTE(zen::ui::UiCommandScope, u8"Advanced/Command Scope")
ZEN_UI_REGISTER_WIDGET(zen::ui::UiViewportSlot)	// viewport id はコード(合成ルート)が与える
