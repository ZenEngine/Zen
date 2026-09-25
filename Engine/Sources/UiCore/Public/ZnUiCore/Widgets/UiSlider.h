#pragma once

#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	/**
	* 水平スライダー(値 0..1)。
	* ドラッグ / クリック位置で値を変え、フォーカス中はナビ左右で NavStep ずつ調整する
	* (左右はフォーカス移動より優先=OnNavAdjust)。OnValueChanged は操作起点の変更のみ発火。
	* SetValue(binding 用)は通知しない。
	*/
	ZNCLASS()
	class ZNUICORE_API UiSlider final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiSlider();

		/** 値の直接設定(0..1 clamp。binding の書き込み先。OnValueChanged は発火しない)。 */
		void SetValue(float value);

		void ApplyDesignerDefaults() override { SetPreferredSize(Vector2f{ 200.0f, 24.0f }); }
		[[nodiscard]] float GetValue() const noexcept { return _value; }

		void SetOnValueChanged(TDelegate<void(float)>&& callback) { _onValueChanged = std::move(callback); }

		/** ナビ左右での増分(既定 0.1)。 */
		void SetNavStep(const float step) noexcept { _navStep = step; }

		void SetStyle(const UiSliderStyle& style);
		[[nodiscard]] const UiSliderStyle& GetStyle() const noexcept { return _style; }

		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnFocusChanged(bool focused) override;
		[[nodiscard]] bool OnNavAdjust(int direction) override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		/** ポインタ x → 値(変更があれば通知+再描画)。 */
		void UpdateValueFromPointer(float x);
		void SetValueInteractive(float value);

		UiSliderStyle _style{};
		TDelegate<void(float)> _onValueChanged{};

		ZNPROPERTY()
		float _value{ 0.5f };

		ZNPROPERTY()
		float _navStep{ 0.1f };
		bool _dragging{ false };
		bool _hovered{ false };
		bool _focused{ false };
	};
}
