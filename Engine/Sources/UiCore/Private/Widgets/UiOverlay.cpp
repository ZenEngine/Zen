#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <memory>
#include <cstdint>

namespace zen::ui
{
	Vector2f UiOverlay::MeasureContent(const UiConstraints& constraints)
	{
		Vector2f desired{};
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			const UiMargin& margin{ child->GetLayoutParams().margin };
			// 子には margin ぶん狭い空間を渡す(unbounded 軸はそのまま)。
			const Vector2f available{
				constraints.HasBoundedWidth() ? constraints.max.GetX() - margin.Horizontal() : kUiUnbounded,
				constraints.HasBoundedHeight() ? constraints.max.GetY() - margin.Vertical() : kUiUnbounded };
			const Vector2f childSize{ child->Measure(UiConstraints::Loose(available)) };
			const float width{ childSize.GetX() + margin.Horizontal() };
			const float height{ childSize.GetY() + margin.Vertical() };
			desired.SetX(desired.GetX() > width ? desired.GetX() : width);
			desired.SetY(desired.GetY() > height ? desired.GetY() : height);
		}
		return desired;
	}

	void UiOverlay::ArrangeContent(const UiRect& finalRect)
	{
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const UiRect area{ finalRect.Deflate(params.margin) };
			const Vector2f desired{ child->Measure(UiConstraints::Loose(area.size)) };

			// 軸ごとに: 点アンカー=desiredサイズ・アンカー値をpivotに配置 / 領域アンカー=領域いっぱい。
			float position[2]{};
			float size[2]{};
			for (int32_t axis{ 0 }; axis < 2; ++axis)
			{
				const float anchorMin{ params.anchors.min[axis] };
				const float anchorMax{ params.anchors.max[axis] };
				const float areaStart{ axis == 0 ? area.Left() : area.Top() };
				const float areaSize{ area.size[axis] };
				if (anchorMin == anchorMax)
				{
					size[axis] = desired[axis];
					position[axis] = areaStart + areaSize * anchorMin - size[axis] * anchorMin;
				}
				else
				{
					position[axis] = areaStart + areaSize * anchorMin;
					size[axis] = areaSize * (anchorMax - anchorMin);
				}
				position[axis] += params.anchorOffset[axis];
			}
			child->Arrange(UiRect{ position[0], position[1], size[0], size[1] });
		}
	}
}
