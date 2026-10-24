#pragma once

#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	/**
	* チェックボックス(箱のみ。ラベルは隣に Text を置く)。
	* クリック / ナビ Accept でトグルし、OnChanged(操作起点の変更のみ)を発火する。
	* SetChecked(binding 用)は通知しない=モデル→UI の一方向反映でループしない。
	*/
	ZNCLASS()
	class ZNUICORE_API UiCheckBox final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiCheckBox();

		/** 状態の直接設定(binding の書き込み先。OnChanged は発火しない)。 */
		void SetChecked(bool checked);
		[[nodiscard]] bool IsChecked() const noexcept { return _checked; }

		/** 操作としてのトグル(OnChanged が発火する)。 */
		void Toggle();

		void SetOnChanged(TDelegate<void(bool)>&& callback) { _onChanged = std::move(callback); }

		void SetStyle(const UiCheckBoxStyle& style);
		[[nodiscard]] const UiCheckBoxStyle& GetStyle() const noexcept { return _style; }

		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnFocusChanged(bool focused) override;
		void OnNavAccept() override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		UiCheckBoxStyle _style{};
		TDelegate<void(bool)> _onChanged{};

		ZNPROPERTY()
		bool _checked{ false };
		bool _hovered{ false };
		bool _focused{ false };
	};
}
