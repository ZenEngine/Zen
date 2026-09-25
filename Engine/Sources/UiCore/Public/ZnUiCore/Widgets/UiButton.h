#pragma once

#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Widgets/UiContentWidget.h>

namespace zen::ui
{
	class UiClickGesture;

	/**
	* ボタン(背景 + 中身 1 つ)。中身の所有は UiContentWidget、配置は「中身の margin + 左右 / 上下の揃え」
	* (UiAlignedContent。既定は中央)。アイコン + 文字のように並べたいときは中身にパネルを置く。
	*
	* - 視覚状態(Normal/Hovered/Pressed)は保持型で持ち、背景色は既定 0.1s の中断可能遷移で
	*   ブレンドする(ホバーアウト途中に押されても現在の見た目の色から繋がる)。
	* - クリック判定は内蔵の UiClickGesture(Down→領域内Up、連打ガード対応)。
	* - focusable(キーボード/パッドの Accept = クリック)。フォーカス中は枠線を描く。
	*/
	ZNCLASS()
	class ZNUICORE_API UiButton final : public UiContentWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr UiPropertyId kBackgroundColorProperty{ 1 };

		UiButton();

		/** リフレクション経由の書き換え後: 状態色/スケールを作り直す。 */
		void OnPropertiesChanged() override;

		/** クリック(ポインタ/ナビ Accept 共通)のコールバック。 */
		void SetOnClick(TDelegate<void()>&& callback);

		void ApplyDesignerDefaults() override { SetPreferredSize(Vector2f{ 160.0f, 48.0f }); }

		/** 中身の Slot = 中身の margin と左右 / 上下の揃え(アンカーは使わない)。 */
		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override { return UiAlignedContent::kSlotFields; }
		/** コマンドに束縛する(クリック=ルーターで実行。CanExecute でなければ無効表示・クリック無効)。 */
		void SetCommand(const UiCommandId id) noexcept { _command = id; }
		[[nodiscard]] UiCommandId GetCommand() const noexcept { return _command; }

		void SetNormalColor(const LinearColor& color);
		void SetHoveredColor(const LinearColor& color);
		void SetPressedColor(const LinearColor& color);
		void SetCornerRadius(float radius);

		/** 名前付きスタイルの一括適用(値コピー)。 */
		void SetStyle(const UiButtonStyle& style);

		/** 連打ガード(この秒数以内の再クリックを無視。0=無効)。 */
		void SetMultiClickGuard(float seconds);

		/**
		* ホバー/押下でのスケール演出(レンダートランスフォーム=レイアウトは動かない)。
		* `.Transition(UiWidget::kRenderScaleProperty, ...)` を宣言すると滑らかに補間される。
		* 既定は 1.0 / 1.0(演出なし)。
		*/
		void SetHoverScale(const float scale) noexcept { _hoverScale = scale; }
		void SetPressedScale(const float scale) noexcept { _pressedScale = scale; }

		[[nodiscard]] bool IsHovered() const noexcept { return _hovered; }
		[[nodiscard]] bool IsPressedVisual() const noexcept { return _pressed; }

		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnFocusChanged(bool focused) override;
		void OnNavAccept() override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		/** 状態(hover/pressed/disabled)に応じた色とスケールを反映する。 */
		void ApplyStateColor();
		void ApplyStateScale();

		UiAnimatedValue _backgroundColor{ 4 };

		ZNPROPERTY()
		LinearColor _normalColor{ LinearColor::FromSrgb(0.20f, 0.22f, 0.27f, 0.90f) };

		ZNPROPERTY()
		LinearColor _hoveredColor{ LinearColor::FromSrgb(0.30f, 0.34f, 0.42f, 0.95f) };

		ZNPROPERTY()
		LinearColor _pressedColor{ LinearColor::FromSrgb(0.14f, 0.15f, 0.18f, 1.00f) };

		ZNPROPERTY()
		LinearColor _disabledColor{ LinearColor::FromSrgb(0.16f, 0.17f, 0.19f, 0.55f) };

		ZNPROPERTY()
		LinearColor _focusBorderColor{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.8f) };

		ZNPROPERTY()
		UiShadowStyle _shadow{};

		ZNPROPERTY()
		float _cornerRadius{ 6.0f };

		ZNPROPERTY()
		float _hoverScale{ 1.0f };

		ZNPROPERTY()
		float _pressedScale{ 1.0f };
		UiClickGesture* _click{ nullptr };	// 所有は UiWidget::_gestures
		TDelegate<void()> _onClick{};
		UiCommandId _command{};
		bool _hovered{ false };
		bool _pressed{ false };
		bool _focused{ false };
	};
}
