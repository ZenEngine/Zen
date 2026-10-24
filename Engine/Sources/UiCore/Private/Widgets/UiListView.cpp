#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiListView.h>

#include <cmath>

namespace zen::ui
{
	namespace
	{
		constexpr float kDoubleClickSeconds{ 0.4f };
		constexpr float kWheelRows{ 3.0f };
	}

	//--- UiListRow

	UiListRow::UiListRow()
	{
		SetVisibility(UiVisibility::Visible);
	}

	UiListView* UiListRow::Owner() const noexcept
	{
		return Cast<UiListView>(GetParent());
	}

	void UiListRow::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiListRow::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	bool UiListRow::OnPointerEvent(const UiPointerEvent& event)
	{
		UiListView* const owner{ Owner() };
		if (owner == nullptr)
		{
			return false;
		}
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				owner->OnRowPressed(_index, event);
				return true;
			}
			return false;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left)
			{
				owner->OnRowReleased(_index, event);
				return true;
			}
			return false;
		default:
			return false;
		}
	}

	void UiListRow::PaintContent(UiPaintContext& context)
	{
		const UiListView* const owner{ Owner() };
		if (owner == nullptr)
		{
			return;
		}
		const UiListStyle& style{ owner->GetStyle() };
		const UiSelectionModel& selection{ owner->GetSelection() };
		const UiRect& rect{ GetArrangedRect() };
		UiDrawList& drawList{ context.DrawList() };
		if (selection.IsSelected(_index))
		{
			drawList.AddRect(rect, context.ApplyOpacity(ToVertexColor((owner->IsFocused() ? style.rowSelected : style.rowSelectedInactive))));
		}
		else if (_hovered)
		{
			drawList.AddRect(rect, context.ApplyOpacity(ToVertexColor(style.rowHovered)));
		}
		if (owner->IsFocused() && selection.GetCurrent() == _index)
		{
			drawList.AddBorder(rect, 1.0f, context.ApplyOpacity(ToVertexColor(style.currentBorder)));
		}
	}

	//--- UiListView

	UiListView::UiListView()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetWantsWheelInput(true);
		SetSemanticRole(UiSemanticRole::ScrollArea);
		_selection.SetOnChanged(TDelegate<void()>::CreateLambda([this] { OnSelectionModelChanged(); }));

		std::unique_ptr<UiScrollBar> bar{ std::make_unique<UiScrollBar>() };
		bar->SetOrientation(UiStackDirection::Vertical);
		bar->SetOnScroll(TDelegate<void(float)>::CreateLambda([this](const float value) { SetScrollOffset(value); }));
		_bar = bar.get();
		SetParent(*bar, this);
		_children.Add(std::move(bar));
	}

	UiListView::~UiListView()
	{
		for (const std::unique_ptr<RowEntry>& row : _rows)
		{
			row->scope.Reset();
		}
	}

	void UiListView::SetItemCount(const std::size_t count)
	{
		if (_itemCount == count)
		{
			return;
		}
		_itemCount = count;
		_selection.SetItemCount(count);
		Refresh();
	}

	void UiListView::SetRowHeight(const float height)
	{
		if (_style.rowHeight == height)
		{
			return;
		}
		_style.rowHeight = height;
		Refresh();
	}

	void UiListView::SetStyle(const UiListStyle& style)
	{
		_style = style;
		Refresh();
	}

	void UiListView::Refresh()
	{
		_refreshRequested = true;
		InvalidateLayout();
	}

	float UiListView::GetMaxScrollOffset() const noexcept
	{
		const float max{ static_cast<float>(_itemCount) * _style.rowHeight - GetArrangedRect().Height() };
		return max > 0.0f ? max : 0.0f;
	}

	void UiListView::SetScrollOffset(const float offset)
	{
		const float max{ GetMaxScrollOffset() };
		const float clamped{ offset < 0.0f ? 0.0f : (offset > max ? max : offset) };
		if (_scrollOffset == clamped)
		{
			return;
		}
		_scrollOffset = clamped;
		InvalidateLayout();
	}

	void UiListView::ScrollToItem(const std::size_t index)
	{
		SetScrollOffset(static_cast<float>(index) * _style.rowHeight);
	}

	void UiListView::EnsureVisible(const std::size_t index)
	{
		if (index >= _itemCount)
		{
			return;
		}
		const float top{ static_cast<float>(index) * _style.rowHeight };
		const float bottom{ top + _style.rowHeight };
		const float height{ GetArrangedRect().Height() };
		if (top < _scrollOffset)
		{
			SetScrollOffset(top);
		}
		else if (bottom > _scrollOffset + height)
		{
			SetScrollOffset(bottom - height);
		}
	}

	std::size_t UiListView::GetFirstVisibleIndex() const noexcept
	{
		return _style.rowHeight > 0.0f ? static_cast<std::size_t>(_scrollOffset / _style.rowHeight) : 0;
	}

	std::size_t UiListView::VisibleRowCapacity() const noexcept
	{
		const float height{ GetArrangedRect().Height() };
		return _style.rowHeight > 0.0f ? static_cast<std::size_t>(std::ceil(height / _style.rowHeight)) + 1 : 0;
	}

	UiListRow* UiListView::FindRow(const std::size_t index) const noexcept
	{
		for (std::size_t i{ 0 }; i < _rows.Num(); ++i)
		{
			if (_rows[i]->index == index)
			{
				return static_cast<UiListRow*>(_children[i].get());
			}
		}
		return nullptr;
	}

	std::unique_ptr<UiWidget> UiListView::CreateRowContent(const std::size_t index)
	{
		return _factory.IsBound() ? _factory.Execute(index) : nullptr;
	}

	void UiListView::RemoveRowAt(const std::size_t slot)
	{
		_rows[slot]->scope.Reset();
		_children[slot]->Unmount();
		_children.RemoveAt(slot);
		_rows.RemoveAt(slot);
	}

	void UiListView::ReconcileRows(const UiRect& finalRect)
	{
		// 可視範囲 [first, end)。
		const std::size_t first{ GetFirstVisibleIndex() };
		std::size_t end{ first + VisibleRowCapacity() };
		end = end < _itemCount ? end : _itemCount;
		// 範囲外・全更新の行を落とす。
		for (std::size_t i{ _rows.Num() }; i-- > 0;)
		{
			const std::size_t index{ _rows[i]->index };
			if (_refreshRequested || index < first || index >= end)
			{
				RemoveRowAt(i);
			}
		}
		_refreshRequested = false;
		// 足りない行を作る(マウント済みのときだけ=Arrange はマウント後にしか来ない)。
		for (std::size_t index{ first }; index < end; ++index)
		{
			if (FindRow(index) != nullptr)
			{
				continue;
			}
			std::unique_ptr<UiListRow> row{ std::make_unique<UiListRow>() };
			row->SetIndex(index);
			if (std::unique_ptr<UiWidget> content{ CreateRowContent(index) })
			{
				content->SetAnchors(UiAnchorPreset::Fill);
				row->AddChild(std::move(content));
			}
			std::unique_ptr<RowEntry> entry{ std::make_unique<RowEntry>() };
			entry->index = index;
			SetParent(*row, this);
			UiWidget& widget{ *row };
			const std::size_t slot{ _rows.Num() };	// 行はバーの前に挿入
			_children.Insert(slot, std::move(row));
			_rows.Add(std::move(entry));
			if (GetRoot() != nullptr)
			{
				widget.Mount(*GetRoot(), _rows[slot]->scope);
			}
		}
		// 配置。
		const float barWidth{ _bar->GetVisibility() == UiVisibility::Collapsed ? 0.0f : _bar->GetDesiredSize().GetX() + 2.0f };
		for (std::size_t i{ 0 }; i < _rows.Num(); ++i)
		{
			UiWidget& row{ *_children[i] };
			const UiRect rect{ finalRect.Left(), finalRect.Top() + static_cast<float>(_rows[i]->index) * _style.rowHeight - _scrollOffset,
				finalRect.Width() - barWidth, _style.rowHeight };
			(void)row.Measure(UiConstraints::Loose(rect.size));
			row.Arrange(rect);
		}
	}

	Vector2f UiListView::MeasureContent(const UiConstraints& constraints)
	{
		(void)_bar->Measure(UiConstraints::Loose(Vector2f{ kUiUnbounded, kUiUnbounded }));
		// 望む高さは「内容」ではなく「既定の可視行数」まで(無制限な親=VStack に置いても全行ぶんに膨らまない=
		// 膨らむと可視行=全行になり仮想化が死ぬ)。実サイズは PreferredSize / Grow / Stretch で決める。
		const float content{ static_cast<float>(_itemCount) * _style.rowHeight };
		const float preferred{ static_cast<float>(_style.defaultVisibleRows) * _style.rowHeight };
		float height{ content < preferred ? content : preferred };
		if (constraints.HasBoundedHeight() && height > constraints.max.GetY())
		{
			height = constraints.max.GetY();
		}
		return Vector2f{ constraints.HasBoundedWidth() ? constraints.max.GetX() : 200.0f, height };
	}

	void UiListView::ArrangeContent(const UiRect& finalRect)
	{
		// オフセットは最大値の変動に備えて毎回クランプ。
		const float max{ static_cast<float>(_itemCount) * _style.rowHeight - finalRect.Height() };
		if (_scrollOffset > (max > 0.0f ? max : 0.0f))
		{
			_scrollOffset = max > 0.0f ? max : 0.0f;
		}
		_bar->SetRange(static_cast<float>(_itemCount) * _style.rowHeight, finalRect.Height());
		_bar->SetValue(_scrollOffset);
		const float thickness{ _bar->GetDesiredSize().GetX() };
		_bar->Arrange(UiRect{ finalRect.Right() - thickness - 2.0f, finalRect.Top(), thickness, finalRect.Height() });
		ReconcileRows(finalRect);
	}

	void UiListView::PaintContent(UiPaintContext& context)
	{
		context.DrawList().AddRoundedRect(GetArrangedRect(), _style.cornerRadius, context.ApplyOpacity(ToVertexColor(_style.background)));
	}

	void UiListView::PaintPostChildren(UiPaintContext& context)
	{
		const LinearColor& border{ _focused ? _style.focusBorder : _style.border };
		context.DrawList().AddBorder(GetArrangedRect(), 1.0f, context.ApplyOpacity(ToVertexColor(border)), UiCornerRadii{ _style.cornerRadius });
	}

	void UiListView::MountChildren(UiRoot& root, UiMountScope& scope)
	{
		_bar->Mount(root, scope);
		for (std::size_t i{ 0 }; i < _rows.Num(); ++i)
		{
			_children[i]->Mount(root, _rows[i]->scope);
		}
	}

	void UiListView::UnmountChildren()
	{
		for (std::size_t i{ _rows.Num() }; i-- > 0;)
		{
			RemoveRowAt(i);
		}
		_bar->Unmount();
	}

	//--- 入力

	void UiListView::OnSelectionModelChanged()
	{
		InvalidatePaint();
		_onSelectionChanged.ExecuteIfBound();
	}

	void UiListView::OnRowPressed(const std::size_t index, const UiPointerEvent& event)
	{
		_selection.Click(index, event.Ctrl(), event.Shift());
		if (_sinceLastPress < kDoubleClickSeconds && _lastPressedIndex == index)
		{
			_onActivated.ExecuteIfBound(index);
			_sinceLastPress = 1.0e9f;
		}
		else
		{
			_sinceLastPress = 0.0f;
		}
		_lastPressedIndex = index;
	}

	void UiListView::OnRowReleased(const std::size_t index, const UiPointerEvent& /*event*/)
	{
		_onItemClicked.ExecuteIfBound(index);
	}

	void UiListView::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	void UiListView::OnFocusedTick(const float deltaSeconds)
	{
		_sinceLastPress += deltaSeconds;
	}

	void UiListView::OnNavAccept()
	{
		if (_selection.GetCurrent() != UiSelectionModel::npos)
		{
			_onActivated.ExecuteIfBound(_selection.GetCurrent());
		}
	}

	void UiListView::MoveCurrent(const std::size_t index, const bool shift, const bool ctrl)
	{
		if (_itemCount == 0)
		{
			return;
		}
		const std::size_t clamped{ index >= _itemCount ? _itemCount - 1 : index };
		if (shift)
		{
			_selection.SelectRangeFromAnchor(clamped);
		}
		else if (ctrl)
		{
			_selection.SetCurrent(clamped);
		}
		else
		{
			_selection.Select(clamped);
		}
		EnsureVisible(clamped);
	}

	bool UiListView::OnKeyEvent(const UiKeyEvent& event)
	{
		if (!event.pressed || _itemCount == 0)
		{
			return false;
		}
		const std::size_t current{ _selection.GetCurrent() == UiSelectionModel::npos ? 0 : _selection.GetCurrent() };
		const std::size_t page{ VisibleRowCapacity() > 1 ? VisibleRowCapacity() - 1 : 1 };
		switch (event.key)
		{
		case Key::UpArrow:
			MoveCurrent(current > 0 ? current - 1 : 0, event.Shift(), event.Ctrl());
			return true;
		case Key::DownArrow:
			MoveCurrent(current + 1, event.Shift(), event.Ctrl());
			return true;
		case Key::Home:
			MoveCurrent(0, event.Shift(), event.Ctrl());
			return true;
		case Key::End:
			MoveCurrent(_itemCount - 1, event.Shift(), event.Ctrl());
			return true;
		case Key::PageUp:
			MoveCurrent(current > page ? current - page : 0, event.Shift(), event.Ctrl());
			return true;
		case Key::PageDown:
			MoveCurrent(current + page, event.Shift(), event.Ctrl());
			return true;
		case Key::Space:
			if (_selection.GetCurrent() != UiSelectionModel::npos)
			{
				_selection.Toggle(_selection.GetCurrent());
			}
			return true;
		case Key::Enter:
		case Key::KeypadEnter:
			OnNavAccept();
			return true;
		case Key::A:
			if (event.Ctrl())
			{
				_selection.SelectAll();
				return true;
			}
			return false;
		default:
			return false;
		}
	}

	bool UiListView::OnPointerEvent(const UiPointerEvent& event)
	{
		if (event.type == UiPointerEventType::Wheel)
		{
			SetScrollOffset(_scrollOffset - event.wheelDelta.GetY() * _style.rowHeight * kWheelRows);
			return true;
		}
		return false;
	}
}
