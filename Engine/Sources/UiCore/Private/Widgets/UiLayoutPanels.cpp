#include <ZnUiCore/Widgets/UiLayoutPanels.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] float MarginAlong(const UiMargin& margin, const int32_t axis) noexcept
		{
			return axis == 0 ? margin.Horizontal() : margin.Vertical();
		}

		[[nodiscard]] bool IsPresent(const UiWidget& child) noexcept
		{
			return child.GetVisibility() != UiVisibility::Collapsed;
		}

		[[nodiscard]] float Max(const float a, const float b) noexcept { return a > b ? a : b; }
		[[nodiscard]] float Clamp0(const float a) noexcept { return a > 0.0f ? a : 0.0f; }
	}

	//--- UiGrid

	void UiGrid::SetRows(const Span<const UiGridLength> rows)
	{
		_rows.Reset();
		for (const UiGridLength& row : rows)
		{
			_rows.Add(row);
		}
		InvalidateLayout();
	}

	void UiGrid::SetColumns(const Span<const UiGridLength> columns)
	{
		_columns.Reset();
		for (const UiGridLength& column : columns)
		{
			_columns.Add(column);
		}
		InvalidateLayout();
	}

	void UiGrid::AddRow(const UiGridLength& row)
	{
		_rows.Add(row);
		InvalidateLayout();
	}

	void UiGrid::AddColumn(const UiGridLength& column)
	{
		_columns.Add(column);
		InvalidateLayout();
	}

	void UiGrid::SetSpacing(const Vector2f spacing)
	{
		if (_spacing == spacing)
		{
			return;
		}
		_spacing = spacing;
		InvalidateLayout();
	}

	std::size_t UiGrid::TrackCount(const int32_t axis) const noexcept
	{
		std::size_t count{ axis == 0 ? ColumnCount() : RowCount() };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const std::size_t end{ axis == 0
				? static_cast<std::size_t>(params.gridColumn) + params.gridColumnSpan
				: static_cast<std::size_t>(params.gridRow) + params.gridRowSpan };
			count = end > count ? end : count;
		}
		return count;
	}

	UiGridLength UiGrid::TrackDef(const int32_t axis, const std::size_t index) const noexcept
	{
		const TArray<UiGridLength>& defs{ axis == 0 ? _columns : _rows };
		return defs.IsEmpty() ? UiGridLength::Star() : defs[index < defs.Num() ? index : defs.Num() - 1];
	}

	void UiGrid::ResolveTracks(const int32_t axis, const float available, const bool bounded, TArray<float>& out) const
	{
		const std::size_t count{ TrackCount(axis) };
		out.Reset();
		for (std::size_t i{ 0 }; i < count; ++i)
		{
			const UiGridLength def{ TrackDef(axis, i) };
			out.Add(def.unit == UiGridUnit::Pixel ? def.value : 0.0f);
		}
		// Auto(および無制限時の Star): スパン 1 の子の望むサイズの最大。
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (!IsPresent(*child))
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const std::size_t start{ axis == 0 ? params.gridColumn : params.gridRow };
			const std::size_t span{ axis == 0 ? params.gridColumnSpan : params.gridRowSpan };
			if (span != 1 || start >= count)
			{
				continue;
			}
			const UiGridLength def{ TrackDef(axis, start) };
			if (def.unit == UiGridUnit::Auto || (def.unit == UiGridUnit::Star && !bounded))
			{
				out[start] = Max(out[start], child->GetDesiredSize()[axis] + MarginAlong(params.margin, axis));
			}
		}
		if (!bounded)
		{
			return;
		}
		// Star: 残りを重みで分配。
		float fixed{ _spacing[axis] * static_cast<float>(count > 0 ? count - 1 : 0) };
		float weights{ 0.0f };
		for (std::size_t i{ 0 }; i < count; ++i)
		{
			const UiGridLength def{ TrackDef(axis, i) };
			if (def.unit == UiGridUnit::Star)
			{
				weights += def.value > 0.0f ? def.value : 0.0f;
			}
			else
			{
				fixed += out[i];
			}
		}
		const float leftover{ Clamp0(available - fixed) };
		for (std::size_t i{ 0 }; i < count; ++i)
		{
			const UiGridLength def{ TrackDef(axis, i) };
			if (def.unit == UiGridUnit::Star)
			{
				out[i] = weights > 0.0f ? leftover * ((def.value > 0.0f ? def.value : 0.0f) / weights) : 0.0f;
			}
		}
	}

	Vector2f UiGrid::MeasureContent(const UiConstraints& constraints)
	{
		// 1) 子を計測(Pixel トラックは幅を制約、他は親の制約をそのまま渡す)。
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (!IsPresent(*child))
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			Vector2f childMax{ constraints.max };
			for (int32_t axis{ 0 }; axis < 2; ++axis)
			{
				const std::size_t start{ axis == 0 ? params.gridColumn : params.gridRow };
				const std::size_t span{ axis == 0 ? params.gridColumnSpan : params.gridRowSpan };
				float pixel{ 0.0f };
				bool allPixel{ true };
				for (std::size_t i{ start }; i < start + span && i < TrackCount(axis); ++i)
				{
					const UiGridLength def{ TrackDef(axis, i) };
					if (def.unit == UiGridUnit::Pixel)
					{
						pixel += def.value;
					}
					else
					{
						allPixel = false;
					}
				}
				if (allPixel)
				{
					childMax[axis] = Clamp0(pixel - MarginAlong(params.margin, axis));
				}
				else if (childMax[axis] != kUiUnbounded)
				{
					childMax[axis] = Clamp0(childMax[axis] - MarginAlong(params.margin, axis));
				}
			}
			(void)child->Measure(UiConstraints::Loose(childMax));
		}
		// 2) トラック解決 → 合計。
		ResolveTracks(0, constraints.max.GetX(), constraints.HasBoundedWidth(), _columnSizes);
		ResolveTracks(1, constraints.max.GetY(), constraints.HasBoundedHeight(), _rowSizes);
		Vector2f total{};
		for (const float width : _columnSizes)
		{
			total.SetX(total.GetX() + width);
		}
		for (const float height : _rowSizes)
		{
			total.SetY(total.GetY() + height);
		}
		total.SetX(total.GetX() + _spacing.GetX() * static_cast<float>(_columnSizes.Num() > 0 ? _columnSizes.Num() - 1 : 0));
		total.SetY(total.GetY() + _spacing.GetY() * static_cast<float>(_rowSizes.Num() > 0 ? _rowSizes.Num() - 1 : 0));
		return total;
	}

	void UiGrid::ArrangeContent(const UiRect& finalRect)
	{
		ResolveTracks(0, finalRect.Width(), true, _columnSizes);
		ResolveTracks(1, finalRect.Height(), true, _rowSizes);
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (!IsPresent(*child))
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			UiRect cell{ finalRect.position, Vector2f{} };
			for (int32_t axis{ 0 }; axis < 2; ++axis)
			{
				const TArray<float>& sizes{ axis == 0 ? _columnSizes : _rowSizes };
				const std::size_t start{ axis == 0 ? params.gridColumn : params.gridRow };
				const std::size_t span{ axis == 0 ? params.gridColumnSpan : params.gridRowSpan };
				float offset{ 0.0f };
				for (std::size_t i{ 0 }; i < start && i < sizes.Num(); ++i)
				{
					offset += sizes[i] + _spacing[axis];
				}
				float length{ 0.0f };
				for (std::size_t i{ start }; i < start + span && i < sizes.Num(); ++i)
				{
					length += sizes[i] + (i > start ? _spacing[axis] : 0.0f);
				}
				cell.position[axis] += offset;
				cell.size[axis] = length;
			}
			// 横方向はセル内で crossAlignment に従う(Start=望む幅で左寄せ … Stretch=セル幅)。縦は常にセル高。
			UiRect slot{ cell.Deflate(params.margin) };
			const float desiredWidth{ child->GetDesiredSize().GetX() };
			if (params.crossAlignment != UiAlignment::Stretch && desiredWidth < slot.Width())
			{
				const float space{ slot.Width() - desiredWidth };
				slot.size.SetX(desiredWidth);
				if (params.crossAlignment == UiAlignment::Center)
				{
					slot.position.SetX(slot.Left() + space * 0.5f);
				}
				else if (params.crossAlignment == UiAlignment::End)
				{
					slot.position.SetX(slot.Left() + space);
				}
			}
			child->Arrange(slot);
		}
	}

	//--- UiDockPanel

	void UiDockPanel::SetLastChildFill(const bool fill)
	{
		if (_lastChildFill == fill)
		{
			return;
		}
		_lastChildFill = fill;
		InvalidateLayout();
	}

	Vector2f UiDockPanel::MeasureContent(const UiConstraints& constraints)
	{
		// 望むサイズ = ドック方向に積んだ合計(WPF と同じ定義)。
		float usedWidth{ 0.0f };
		float usedHeight{ 0.0f };
		float maxWidth{ 0.0f };
		float maxHeight{ 0.0f };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (!IsPresent(*child))
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const Vector2f available{
				constraints.HasBoundedWidth() ? Clamp0(constraints.max.GetX() - usedWidth - params.margin.Horizontal()) : kUiUnbounded,
				constraints.HasBoundedHeight() ? Clamp0(constraints.max.GetY() - usedHeight - params.margin.Vertical()) : kUiUnbounded };
			const Vector2f size{ child->Measure(UiConstraints::Loose(available)) };
			const float width{ size.GetX() + params.margin.Horizontal() };
			const float height{ size.GetY() + params.margin.Vertical() };
			switch (params.dock)
			{
			case UiDock::Left:
			case UiDock::Right:
				maxHeight = Max(maxHeight, usedHeight + height);
				usedWidth += width;
				break;
			case UiDock::Top:
			case UiDock::Bottom:
				maxWidth = Max(maxWidth, usedWidth + width);
				usedHeight += height;
				break;
			}
		}
		return Vector2f{ Max(maxWidth, usedWidth), Max(maxHeight, usedHeight) };
	}

	void UiDockPanel::ArrangeContent(const UiRect& finalRect)
	{
		UiRect remaining{ finalRect };
		std::size_t present{ 0 };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			present += IsPresent(*child) ? 1 : 0;
		}
		std::size_t index{ 0 };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (!IsPresent(*child))
			{
				continue;
			}
			++index;
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const Vector2f desired{ child->GetDesiredSize() };
			const float width{ desired.GetX() + params.margin.Horizontal() };
			const float height{ desired.GetY() + params.margin.Vertical() };
			UiRect slot{ remaining };
			const bool fill{ _lastChildFill && index == present };
			if (!fill)
			{
				switch (params.dock)
				{
				case UiDock::Left:
					slot.size.SetX(width < remaining.Width() ? width : remaining.Width());
					remaining.position.SetX(remaining.Left() + slot.Width());
					remaining.size.SetX(Clamp0(remaining.Width() - slot.Width()));
					break;
				case UiDock::Right:
					slot.size.SetX(width < remaining.Width() ? width : remaining.Width());
					slot.position.SetX(remaining.Right() - slot.Width());
					remaining.size.SetX(Clamp0(remaining.Width() - slot.Width()));
					break;
				case UiDock::Top:
					slot.size.SetY(height < remaining.Height() ? height : remaining.Height());
					remaining.position.SetY(remaining.Top() + slot.Height());
					remaining.size.SetY(Clamp0(remaining.Height() - slot.Height()));
					break;
				case UiDock::Bottom:
					slot.size.SetY(height < remaining.Height() ? height : remaining.Height());
					slot.position.SetY(remaining.Bottom() - slot.Height());
					remaining.size.SetY(Clamp0(remaining.Height() - slot.Height()));
					break;
				}
			}
			child->Arrange(slot.Deflate(params.margin));
		}
	}

	//--- UiWrapPanel

	void UiWrapPanel::SetDirection(const UiStackDirection direction)
	{
		if (_direction == direction)
		{
			return;
		}
		_direction = direction;
		InvalidateLayout();
	}

	void UiWrapPanel::SetSpacing(const Vector2f spacing)
	{
		if (_spacing == spacing)
		{
			return;
		}
		_spacing = spacing;
		InvalidateLayout();
	}

	Vector2f UiWrapPanel::Flow(const UiRect& area, const bool bounded, const bool arrange)
	{
		const int32_t main{ _direction == UiStackDirection::Horizontal ? 0 : 1 };
		const int32_t cross{ 1 - main };
		const float limit{ bounded ? area.size[main] : kUiUnbounded };
		float lineStart{ area.position[cross] };
		float cursor{ area.position[main] };
		float lineCross{ 0.0f };
		float maxMain{ 0.0f };
		TArray<UiWidget*> line;
		const auto flushLine{ [&]
		{
			if (arrange)
			{
				float x{ area.position[main] };
				for (UiWidget* const child : line)
				{
					const UiLayoutParams& params{ child->GetLayoutParams() };
					const Vector2f desired{ child->GetDesiredSize() };
					UiRect rect{};
					rect.position[main] = x;
					rect.position[cross] = lineStart;
					rect.size[main] = desired[main] + MarginAlong(params.margin, main);
					rect.size[cross] = lineCross;
					child->Arrange(rect.Deflate(params.margin));
					x += rect.size[main] + _spacing[main];
				}
			}
			maxMain = Max(maxMain, cursor - area.position[main] - (line.IsEmpty() ? 0.0f : _spacing[main]));
			lineStart += lineCross + _spacing[cross];
			cursor = area.position[main];
			lineCross = 0.0f;
			line.Reset();
		} };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (!IsPresent(*child))
			{
				continue;
			}
			const UiLayoutParams& params{ child->GetLayoutParams() };
			const Vector2f desired{ child->GetDesiredSize() };
			const float length{ desired[main] + MarginAlong(params.margin, main) };
			if (!line.IsEmpty() && cursor - area.position[main] + length > limit)
			{
				flushLine();
			}
			line.Add(child.get());
			cursor += length + _spacing[main];
			lineCross = Max(lineCross, desired[cross] + MarginAlong(params.margin, cross));
		}
		if (!line.IsEmpty())
		{
			flushLine();
			lineStart -= _spacing[cross];	// 最終行の後ろの spacing は含めない
		}
		Vector2f total{};
		total[main] = maxMain;
		total[cross] = lineStart - area.position[cross];
		return total;
	}

	Vector2f UiWrapPanel::MeasureContent(const UiConstraints& constraints)
	{
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (IsPresent(*child))
			{
				(void)child->Measure(UiConstraints::Loose(Vector2f{ kUiUnbounded, kUiUnbounded }));
			}
		}
		const int32_t main{ _direction == UiStackDirection::Horizontal ? 0 : 1 };
		// 主軸の折返し幅: PreferredSize が指定されていればそれ(親の制約より優先=固定幅の折返し)。
		Vector2f limit{ constraints.max };
		bool bounded{ main == 0 ? constraints.HasBoundedWidth() : constraints.HasBoundedHeight() };
		if (GetPreferredSize()[main] > 0.0f)
		{
			limit[main] = GetPreferredSize()[main];
			bounded = true;
		}
		return Flow(UiRect{ Vector2f{}, limit }, bounded, /*arrange*/ false);
	}

	void UiWrapPanel::ArrangeContent(const UiRect& finalRect)
	{
		(void)Flow(finalRect, true, /*arrange*/ true);
	}
}
