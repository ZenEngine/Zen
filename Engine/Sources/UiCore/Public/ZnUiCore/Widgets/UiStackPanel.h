#pragma once

#include <ZnUiCore/Widgets/UiPanel.h>

namespace zen::ui
{
	/**
	* 主軸方向へ子を並べるパネル(縦/横)。
	*
	* - 主軸: 子は desired サイズ。UiLayoutParams.flexGrow > 0 の子が余白を比率で分け合う。
	* - 交差軸: UiLayoutParams.crossAlignment(Start/Center/End/Stretch)。
	* - Spacing は子の間にのみ入る。
	*/
	class ZNUICORE_API UiStackPanel : public UiPanel
	{
	public:
		void SetDirection(UiStackDirection direction);
		[[nodiscard]] UiStackDirection GetDirection() const noexcept { return _direction; }

		void SetSpacing(float spacing);
		[[nodiscard]] float GetSpacing() const noexcept { return _spacing; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;

	private:
		UiStackDirection _direction{ UiStackDirection::Vertical };
		float _spacing{ 0.0f };
	};
}
