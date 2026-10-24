#pragma once

#include <ZnUiCore/Widgets/UiPanel.h>

namespace zen::ui
{
	/**
	* アンカー配置の重ね合わせコンテナ(子は追加順=奥→手前)。
	*
	* 各子は自分の UiLayoutParams.anchors で親矩形(子marginでdeflate済み)に配置される。
	* 軸ごとに: 点アンカー(min==max)なら desired サイズ+アンカー点を基準(pivot=anchor値)、
	* 領域アンカー(min!=max)ならアンカー領域いっぱいに広がる。anchorOffset を最後に加算。
	*/
	ZNCLASS()
	class ZNUICORE_API UiOverlay : public UiPanel
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override
		{
			return UiSlotFields::Margin | UiSlotFields::Anchors | UiSlotFields::AnchorOffset;
		}

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
	};
}
