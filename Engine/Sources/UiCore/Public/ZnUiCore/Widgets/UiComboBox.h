#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Text/UiCachedText.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	struct UiComboBoxStyle final
	{
		LinearColor background{ LinearColor::FromSrgb(0.20f, 0.22f, 0.27f, 0.90f) };
		LinearColor backgroundHovered{ LinearColor::FromSrgb(0.30f, 0.34f, 0.42f, 0.95f) };
		LinearColor border{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.12f) };
		LinearColor focusBorder{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		LinearColor text{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };
		LinearColor placeholder{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.4f) };
		LinearColor arrow{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.7f) };
		float fontSize{ 16.0f };
		float height{ 30.0f };
		float cornerRadius{ 4.0f };
		float padding{ 10.0f };
		float rowHeight{ 26.0f };
		std::size_t maxVisibleRows{ 8 };
		std::size_t searchThreshold{ 10 };	// この数以上の項目で検索欄を出す(0=常に)
	};

	/**
	* コンボボックス(文字列項目)。クリック/Enter/Space でポップアップ(検索欄+仮想化リスト)を開く。
	*
	* - 閉じたまま ↑↓ で選択を動かせる。
	* - 検索欄はしきい値以上の項目数で自動表示(部分一致、大文字小文字無視の ASCII)。
	* - OnSelectionChanged は操作起点のみ(SetSelectedIndex は通知しない)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiComboBox final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr std::size_t npos{ static_cast<std::size_t>(-1) };

		UiComboBox();

		void SetItems(Span<const StringView> items);
		void AddItem(StringView item);
		void ClearItems();
		[[nodiscard]] std::size_t GetItemCount() const noexcept { return _items.Num(); }
		[[nodiscard]] StringView GetItem(const std::size_t index) const noexcept { return index < _items.Num() ? _items[index].ToView() : StringView{}; }

		void SetSelectedIndex(std::size_t index);
		[[nodiscard]] std::size_t GetSelectedIndex() const noexcept { return _selected; }
		[[nodiscard]] StringView GetSelectedText() const noexcept { return GetItem(_selected); }
		void SetPlaceholder(StringView text);
		void SetStyle(const UiComboBoxStyle& style);
		void SetOnSelectionChanged(TDelegate<void(std::size_t)>&& callback) { _onSelectionChanged = std::move(callback); }

		void Open();
		void Close();
		[[nodiscard]] bool IsOpen() const noexcept;

		//--- UiWidget
		[[nodiscard]] bool WantsKeyboard() const noexcept override { return true; }
		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override;
		void OnNavAccept() override { Open(); }
		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnFocusChanged(bool focused) override;
		[[nodiscard]] CursorShape GetCursorShape() const noexcept override { return CursorShape::Hand; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		void SelectInteractive(std::size_t index);
		void ApplyFilter(StringView filter);

		TArray<String> _items;
		TArray<std::size_t> _filtered;	// ポップアップ表示中の絞り込み(元インデックス)
		UiCachedText _label;
		String _placeholder;
		UiComboBoxStyle _style{};
		TDelegate<void(std::size_t)> _onSelectionChanged{};
		UiPopupId _popup{ kUiPopupNone };
		UiWidgetHandle _list{};
		std::size_t _selected{ npos };
		bool _hovered{ false };
		bool _focused{ false };
	};
}
