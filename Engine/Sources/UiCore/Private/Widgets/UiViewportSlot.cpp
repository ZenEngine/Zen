#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <ZnUiCore/Paint/UiPaintContext.h>

namespace zen::ui
{
	void UiViewportSlot::PaintContent(UiPaintContext& context)
	{
		// ピクセルは描かない。arranged 矩形(=layout の結果)を合成項目として発行するだけ。
		// paint 順=木順が合成の重なり順になる(採番は UiPaintContext)。
		const UiRect& rect{ GetArrangedRect() };
		if (_viewportId != 0 && !rect.IsEmpty())
		{
			context.AddViewportSlot(_viewportId, rect);
		}
	}
}
