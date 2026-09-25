#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/Text/UiTextEditBuffer.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	struct UiTextBoxStyle final
	{
		LinearColor background{ LinearColor::FromSrgb(0.09f, 0.10f, 0.12f, 1.0f) };
		LinearColor backgroundFocused{ LinearColor::FromSrgb(0.07f, 0.08f, 0.10f, 1.0f) };
		LinearColor border{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.14f) };
		LinearColor borderHovered{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.28f) };
		LinearColor borderFocused{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		LinearColor text{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };
		LinearColor placeholder{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.35f) };
		LinearColor selection{ LinearColor::FromSrgb(0.35f, 0.60f, 1.0f, 0.45f) };
		LinearColor caret{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };
		LinearColor composition{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };	// IME 未確定の下線
		LinearColor disabled{ LinearColor::FromSrgb(0.16f, 0.17f, 0.19f, 0.55f) };
		float fontSize{ 16.0f };
		float cornerRadius{ 4.0f };
		float borderThickness{ 1.0f };
		UiMargin padding{ 8.0f, 5.0f, 8.0f, 5.0f };
	};

	/**
	* テキスト入力(単一行既定 / 複数行)。
	*
	* - 編集モデルは UiTextEditBuffer(書記素/単語移動・選択・undo・IME 未確定)、キャレット/選択/
	*   ヒットは UiTextGeometry(provider 非依存)。このウィジェットは「描画・入力の翻訳・スクロール」だけ。
	* - キー: 矢印(Shift=選択、Ctrl=単語)、Home/End(Ctrl=文書)、Backspace/Delete(Ctrl=単語)、
	*   Ctrl+A/C/X/V/Z/Y、Enter(単一行=OnSubmit、複数行=改行)。Tab/Escape は消費しない(ナビ/モーダルへ)。
	* - IME: 未確定文字列は本文と別に描き(下線)、候補窓はキャレット位置(GetImeCaretRect)に出る。
	* - マウス: クリックでキャレット、ドラッグで選択、ダブルクリックで単語、トリプルで全選択。
	* - 通知: OnTextChanged(操作起点の変更のみ。SetText は通知しない=binding でループしない)、OnSubmit。
	*/
	ZNCLASS()
	class ZNUICORE_API UiTextBox final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiTextBox();

		void OnPropertiesChanged() override;

		/** モデル→UI(通知しない)。編集中(IME 未確定中)は次の確定まで持ち越さず、単に無視する。 */
		void SetText(StringView text);
		[[nodiscard]] StringView GetText() const noexcept { return _buffer.GetText(); }

		void SetPlaceholder(StringView text);

		void ApplyDesignerDefaults() override
		{
			SetPreferredSize(Vector2f{ 200.0f, 36.0f });
			SetPlaceholder(u8"Text");
		}
		void SetFontSize(float size);
		void SetMultiLine(bool multiLine);
		[[nodiscard]] bool IsMultiLine() const noexcept { return _multiLine; }
		void SetReadOnly(bool readOnly);
		[[nodiscard]] bool IsReadOnly() const noexcept { return _readOnly; }
		void SetMaxLength(const std::size_t maxLength) noexcept { _buffer.SetMaxLength(maxLength); }
		void SetStyle(const UiTextBoxStyle& style);
		[[nodiscard]] const UiTextBoxStyle& GetStyle() const noexcept { return _style; }

		void SetOnTextChanged(TDelegate<void(StringView)>&& callback) { _onTextChanged = std::move(callback); }
		void SetOnSubmit(TDelegate<void(StringView)>&& callback) { _onSubmit = std::move(callback); }

		void SelectAll();
		[[nodiscard]] UiTextEditBuffer& GetBuffer() noexcept { return _buffer; }
		[[nodiscard]] const UiTextEditBuffer& GetBuffer() const noexcept { return _buffer; }

		/** キャレットの矩形(UiRoot ローカル。テスト/IME 用)。 */
		[[nodiscard]] UiRect GetCaretRect() const noexcept;

		//--- UiWidget

		[[nodiscard]] bool WantsTextInput() const noexcept override { return true; }
		[[nodiscard]] UiRect GetImeCaretRect() const noexcept override { return GetCaretRect(); }
		[[nodiscard]] CursorShape GetCursorShape() const noexcept override { return CursorShape::TextInput; }
		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override;
		[[nodiscard]] bool OnTextInput(const UiTextInputEvent& event) override;
		[[nodiscard]] bool OnImeComposition(const UiImeCompositionEvent& event) override;
		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnFocusChanged(bool focused) override;
		void OnFocusedTick(float deltaSeconds) override;
		[[nodiscard]] bool ClipsChildren() const noexcept override { return true; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		/** 表示テキスト(本文+未確定)を整形し直す(必要なときだけ)。 */
		void EnsureShaped(IUiFontProvider& provider);
		/** 内側矩形(パディングを除いた編集領域)。 */
		[[nodiscard]] UiRect InnerRect() const noexcept;
		/** テキスト原点(内側左上 − スクロール)。 */
		[[nodiscard]] Vector2f TextOrigin() const noexcept;
		[[nodiscard]] float LineHeight() const noexcept;
		[[nodiscard]] uint32_t HitTest(Vector2f position) const noexcept;
		void ScrollCaretIntoView();
		void AfterEdit();
		void NotifyIfChanged();
		void ResetBlink();
		void Copy();
		void Cut();
		void Paste();

		UiTextEditBuffer _buffer;
		UiTextBoxStyle _style{};
		TDelegate<void(StringView)> _onTextChanged{};
		TDelegate<void(StringView)> _onSubmit{};

		ZNPROPERTY()
		String _placeholder{};

		ZNPROPERTY()
		bool _multiLine{ false };

		ZNPROPERTY()
		bool _readOnly{ false };

		// 整形キャッシュ(表示テキスト・折返し幅・グリフ世代が変わった時だけ再整形)。
		UiShapedText _shaped;
		String _shapedText;
		float _shapedWrapWidth{ -1.0f };
		uint32_t _shapedFontVersion{ 0 };
		float _cachedLineHeight{ 0.0f };
		bool _shapeDirty{ true };
		bool _shapedIsPlaceholder{ false };

		Vector2f _scroll{};
		float _blinkSeconds{ 0.0f };
		float _sinceLastDown{ 1.0e9f };
		Vector2f _lastDownPosition{};
		uint64_t _notifiedRevision{ 0 };
		int _clickCount{ 0 };
		bool _dragSelecting{ false };
		bool _hovered{ false };
		bool _focused{ false };
		bool _caretVisible{ true };
	};
}
