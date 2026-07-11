#pragma once

#include <ZnUiCore/Widgets/UiOverlay.h>

namespace zen::ui
{
	class UiClickGesture;

	/**
	* ボタン(背景+任意コンテンツの重ね合わせ)。
	*
	* - 視覚状態(Normal/Hovered/Pressed)は保持型で持ち、背景色は既定 0.1s の中断可能遷移で
	*   ブレンドする(ホバーアウト途中に押されても現在の見た目の色から繋がる)。
	* - クリック判定は内蔵の UiClickGesture(Down→領域内Up、連打ガード対応)。
	* - focusable(キーボード/パッドの Accept = クリック)。フォーカス中は枠線を描く。
	*/
	class ZNUICORE_API UiButton final : public UiOverlay
	{
	public:
		static constexpr UiPropertyId kBackgroundColorProperty{ 1 };

		UiButton();

		/** クリック(ポインタ/ナビ Accept 共通)のコールバック。 */
		void SetOnClick(TDelegate<void()>&& callback);

		void SetNormalColor(const UiColor& color);
		void SetHoveredColor(const UiColor& color);
		void SetPressedColor(const UiColor& color);
		void SetCornerRadius(float radius);

		/** 連打ガード(この秒数以内の再クリックを無視。0=無効)。 */
		void SetMultiClickGuard(float seconds);

		[[nodiscard]] bool IsHovered() const noexcept { return _hovered; }
		[[nodiscard]] bool IsPressedVisual() const noexcept { return _pressed; }

		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnFocusChanged(bool focused) override;
		void OnNavAccept() override;

	protected:
		void OnPointerEvent(const UiPointerEvent& event) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		void ApplyStateColor();

		UiAnimatedValue _backgroundColor{ 4 };
		UiColor _normalColor{ 0.20f, 0.22f, 0.27f, 0.90f };
		UiColor _hoveredColor{ 0.30f, 0.34f, 0.42f, 0.95f };
		UiColor _pressedColor{ 0.14f, 0.15f, 0.18f, 1.00f };
		UiColor _focusBorderColor{ 1.0f, 1.0f, 1.0f, 0.8f };
		float _cornerRadius{ 6.0f };
		UiClickGesture* _click{ nullptr };	// 所有は UiWidget::_gestures
		TDelegate<void()> _onClick{};
		bool _hovered{ false };
		bool _pressed{ false };
		bool _focused{ false };
	};
}
