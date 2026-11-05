#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <cstdint>
#include <cstddef>
#include <memory>

namespace zen::ui
{
	namespace
	{
		/** 主軸=0 / 交差軸=1 で成分アクセスするための軸インデックス。 */
		struct StackAxes final
		{
			int32_t main;
			int32_t cross;
		};

		StackAxes AxesOf(const UiStackDirection direction) noexcept
		{
			return direction == UiStackDirection::Vertical ? StackAxes{ 1, 0 } : StackAxes{ 0, 1 };
		}

		float UiStackPanelMarginAlong(const UiMargin& margin, const int32_t axis) noexcept
		{
			return axis == 0 ? margin.Horizontal() : margin.Vertical();
		}

		float MarginStart(const UiMargin& margin, const int32_t axis) noexcept
		{
			return axis == 0 ? margin.left : margin.top;
		}
	}

	void UiStackPanel::SetDirection(const UiStackDirection direction)
	{
		if (_direction == direction)
		{
			return;
		}
		_direction = direction;
		InvalidateLayout();
	}

	void UiStackPanel::SetSpacing(const float spacing)
	{
		if (_spacing == spacing)
		{
			return;
		}
		_spacing = spacing;
		InvalidateLayout();
	}

	Vector2f UiStackPanel::MeasureContent(const UiConstraints& constraints)
	{
		const StackAxes axes{ AxesOf(_direction) };

		float mainTotal{ 0.0f };
		float crossMax{ 0.0f };
		std::size_t presentCount{ 0 };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;	// Collapsed はレイアウト非占有(spacing も入れない)
			}
			++presentCount;
			const UiMargin& margin{ child->GetLayoutParams().margin };
			// 主軸は無制限、交差軸は親の制約から margin を引いて渡す。
			Vector2f childMax{ kUiUnbounded, kUiUnbounded };
			const bool crossBounded{ axes.cross == 0 ? constraints.HasBoundedWidth() : constraints.HasBoundedHeight() };
			if (crossBounded)
			{
				childMax[axes.cross] = constraints.max[axes.cross] - UiStackPanelMarginAlong(margin, axes.cross);
			}
			const Vector2f childSize{ child->Measure(UiConstraints{ Vector2f{}, childMax }) };

			mainTotal += childSize[axes.main] + UiStackPanelMarginAlong(margin, axes.main);
			const float cross{ childSize[axes.cross] + UiStackPanelMarginAlong(margin, axes.cross) };
			crossMax = crossMax > cross ? crossMax : cross;
		}
		if (presentCount > 1)
		{
			mainTotal += _spacing * static_cast<float>(presentCount - 1);
		}

		Vector2f desired{};
		desired[axes.main] = mainTotal;
		desired[axes.cross] = crossMax;
		return desired;
	}

	void UiStackPanel::ArrangeContent(const UiRect& finalRect)
	{
		const StackAxes axes{ AxesOf(_direction) };

		// 余白(desired 合計との差)を flexGrow の比率で分配する。
		float contentMain{ 0.0f };
		float totalGrow{ 0.0f };
		std::size_t presentCount{ 0 };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			++presentCount;
			const UiLayoutParams& params{ child->GetLayoutParams() };
			contentMain += child->GetDesiredSize()[axes.main] + UiStackPanelMarginAlong(params.margin, axes.main);
			totalGrow += params.flexGrow;
		}
		if (presentCount > 1)
		{
			contentMain += _spacing * static_cast<float>(presentCount - 1);
		}
		const float available{ finalRect.size[axes.main] - contentMain };
		const float leftover{ available > 0.0f ? available : 0.0f };

		float cursor{ finalRect.position[axes.main] };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const UiMargin& margin{ params.margin };
			const Vector2f desired{ child->GetDesiredSize() };

			float mainSize{ desired[axes.main] };
			if (params.flexGrow > 0.0f && totalGrow > 0.0f)
			{
				mainSize += leftover * (params.flexGrow / totalGrow);
			}

			const float crossSpace{ finalRect.size[axes.cross] - UiStackPanelMarginAlong(margin, axes.cross) };
			float crossSize{ desired[axes.cross] };
			float crossOffset{ MarginStart(margin, axes.cross) };
			switch (params.crossAlignment)
			{
			case UiAlignment::Start:
				break;
			case UiAlignment::Center:
				crossOffset += (crossSpace - crossSize) * 0.5f;
				break;
			case UiAlignment::End:
				crossOffset += crossSpace - crossSize;
				break;
			case UiAlignment::Stretch:
				crossSize = crossSpace > 0.0f ? crossSpace : 0.0f;
				break;
			}

			UiRect childRect{};
			childRect.position[axes.main] = cursor + MarginStart(margin, axes.main);
			childRect.position[axes.cross] = finalRect.position[axes.cross] + crossOffset;
			childRect.size[axes.main] = mainSize;
			childRect.size[axes.cross] = crossSize;
			child->Arrange(childRect);

			cursor += mainSize + UiStackPanelMarginAlong(margin, axes.main) + _spacing;
		}
	}
}
