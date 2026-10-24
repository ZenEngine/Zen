#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTreeView.h>

namespace zen::ui
{
	namespace
	{
		constexpr float kExpanderWidth{ 18.0f };
	}

	//--- UiTreeExpander

	UiTreeExpander::UiTreeExpander()
	{
		SetVisibility(UiVisibility::Visible);
	}

	UiTreeView* UiTreeExpander::Owner() const noexcept
	{
		for (UiWidget* widget{ GetParent() }; widget != nullptr; widget = widget->GetParent())
		{
			if (UiTreeView* const tree{ Cast<UiTreeView>(widget) })
			{
				return tree;
			}
		}
		return nullptr;
	}

	Vector2f UiTreeExpander::MeasureContent(const UiConstraints& /*constraints*/)
	{
		return Vector2f{ kExpanderWidth, 0.0f };
	}

	void UiTreeExpander::PaintContent(UiPaintContext& context)
	{
		const Vector2f center{ GetArrangedRect().Center() };
		const float half{ 3.5f };
		const uint32_t color{ context.ApplyOpacity(ToVertexColor(LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.7f))) };
		UiDrawList& drawList{ context.DrawList() };
		if (_expanded)
		{
			// 下向き
			drawList.AddLine(Vector2f{ center.GetX() - half, center.GetY() - half * 0.5f }, Vector2f{ center.GetX(), center.GetY() + half * 0.5f }, 1.5f, color);
			drawList.AddLine(Vector2f{ center.GetX(), center.GetY() + half * 0.5f }, Vector2f{ center.GetX() + half, center.GetY() - half * 0.5f }, 1.5f, color);
		}
		else
		{
			// 右向き
			drawList.AddLine(Vector2f{ center.GetX() - half * 0.5f, center.GetY() - half }, Vector2f{ center.GetX() + half * 0.5f, center.GetY() }, 1.5f, color);
			drawList.AddLine(Vector2f{ center.GetX() + half * 0.5f, center.GetY() }, Vector2f{ center.GetX() - half * 0.5f, center.GetY() + half }, 1.5f, color);
		}
	}

	bool UiTreeExpander::OnPointerEvent(const UiPointerEvent& event)
	{
		if (event.type == UiPointerEventType::Down && event.button == MouseButton::Left)
		{
			if (UiTreeView* const tree{ Owner() })
			{
				tree->ToggleExpanded(_node);
			}
			return true;	// 行の選択は動かさない
		}
		return event.type == UiPointerEventType::Up;
	}

	//--- UiTreeView

	UiTreeView::UiTreeView() = default;

	void UiTreeView::SetAdapter(UiTreeAdapter&& adapter)
	{
		_adapter = std::move(adapter);
		Rebuild();
	}

	void UiTreeView::SetIndent(const float indent)
	{
		_indent = indent;
		Refresh();
	}

	bool UiTreeView::IsExpanded(const UiTreeNodeId node) const noexcept
	{
		for (const UiTreeNodeId expanded : _expanded)
		{
			if (expanded == node)
			{
				return true;
			}
		}
		return false;
	}

	void UiTreeView::SetExpanded(const UiTreeNodeId node, const bool expanded)
	{
		if (IsExpanded(node) == expanded)
		{
			return;
		}
		if (expanded)
		{
			_expanded.Add(node);
		}
		else
		{
			for (std::size_t i{ 0 }; i < _expanded.Num(); ++i)
			{
				if (_expanded[i] == node)
				{
					_expanded.SwapRemove(i);
					break;
				}
			}
		}
		Rebuild();
	}

	void UiTreeView::ToggleExpanded(const UiTreeNodeId node)
	{
		SetExpanded(node, !IsExpanded(node));
	}

	void UiTreeView::ExpandRecursive(const UiTreeNodeId node)
	{
		const std::size_t count{ _adapter.childCount.IsBound() ? _adapter.childCount.Execute(node) : 0 };
		if (count == 0)
		{
			return;
		}
		if (node != kUiTreeRoot && !IsExpanded(node))
		{
			_expanded.Add(node);
		}
		for (std::size_t i{ 0 }; i < count; ++i)
		{
			ExpandRecursive(_adapter.child.Execute(node, i));
		}
	}

	void UiTreeView::ExpandAll()
	{
		ExpandRecursive(kUiTreeRoot);
		Rebuild();
	}

	void UiTreeView::CollapseAll()
	{
		_expanded.Reset();
		Rebuild();
	}

	void UiTreeView::Flatten(const UiTreeNodeId parent, const std::size_t depth, const std::size_t parentRow)
	{
		const std::size_t count{ _adapter.childCount.Execute(parent) };
		for (std::size_t i{ 0 }; i < count; ++i)
		{
			const UiTreeNodeId node{ _adapter.child.Execute(parent, i) };
			FlatRow& row{ _flat.Emplace() };
			row.node = node;
			row.depth = depth;
			row.parentRow = parentRow;
			row.hasChildren = _adapter.childCount.Execute(node) > 0;
			if (row.hasChildren && IsExpanded(node))
			{
				Flatten(node, depth + 1, _flat.Num() - 1);
			}
		}
	}

	void UiTreeView::Rebuild()
	{
		// 選択はノード id で保ち、平坦化後に行へ写す。
		const UiTreeNodeId currentNode{ GetNodeAt(GetSelection().GetCurrent()) };
		TArray<UiTreeNodeId> selectedNodes;
		for (const std::size_t row : GetSelection().GetSelected())
		{
			selectedNodes.Add(GetNodeAt(row));
		}
		_flat.Reset();
		if (_adapter.childCount.IsBound() && _adapter.child.IsBound())
		{
			Flatten(kUiTreeRoot, 0, UiSelectionModel::npos);
		}
		SetItemCount(_flat.Num());
		UiSelectionModel& selection{ GetSelection() };
		selection.Clear();
		for (const UiTreeNodeId node : selectedNodes)
		{
			const std::size_t row{ FindRowOf(node) };
			if (row != UiSelectionModel::npos)
			{
				selection.Toggle(row);
			}
		}
		if (const std::size_t row{ FindRowOf(currentNode) }; row != UiSelectionModel::npos)
		{
			selection.SetCurrent(row);
		}
		Refresh();
	}

	UiTreeNodeId UiTreeView::GetNodeAt(const std::size_t row) const noexcept
	{
		return row < _flat.Num() ? _flat[row].node : kUiTreeRoot;
	}

	std::size_t UiTreeView::GetDepthAt(const std::size_t row) const noexcept
	{
		return row < _flat.Num() ? _flat[row].depth : 0;
	}

	std::size_t UiTreeView::FindRowOf(const UiTreeNodeId node) const noexcept
	{
		if (node == kUiTreeRoot)
		{
			return UiSelectionModel::npos;
		}
		for (std::size_t i{ 0 }; i < _flat.Num(); ++i)
		{
			if (_flat[i].node == node)
			{
				return i;
			}
		}
		return UiSelectionModel::npos;
	}

	std::size_t UiTreeView::GetParentRow(const std::size_t row) const noexcept
	{
		return row < _flat.Num() ? _flat[row].parentRow : UiSelectionModel::npos;
	}

	std::unique_ptr<UiWidget> UiTreeView::CreateRowContent(const std::size_t index)
	{
		if (index >= _flat.Num())
		{
			return nullptr;
		}
		const FlatRow& flat{ _flat[index] };
		std::unique_ptr<UiStackPanel> line{ std::make_unique<UiStackPanel>() };
		line->SetDirection(UiStackDirection::Horizontal);
		// インデント
		std::unique_ptr<UiWidget> indent{ std::make_unique<UiWidget>() };
		indent->SetPreferredSize(Vector2f{ _indent * static_cast<float>(flat.depth) + 4.0f, 1.0f });
		line->AddChild(std::move(indent));
		// 矢印(子が無ければ同じ幅の空き)
		if (flat.hasChildren)
		{
			std::unique_ptr<UiTreeExpander> expander{ std::make_unique<UiTreeExpander>() };
			expander->SetNode(flat.node, IsExpanded(flat.node));
			expander->SetCrossAlignment(UiAlignment::Stretch);
			line->AddChild(std::move(expander));
		}
		else
		{
			std::unique_ptr<UiWidget> spacer{ std::make_unique<UiWidget>() };
			spacer->SetPreferredSize(Vector2f{ kExpanderWidth, 1.0f });
			line->AddChild(std::move(spacer));
		}
		if (_adapter.buildRow.IsBound())
		{
			if (std::unique_ptr<UiWidget> content{ _adapter.buildRow.Execute(flat.node) })
			{
				content->SetCrossAlignment(UiAlignment::Center);
				content->SetFlexGrow(1.0f);
				line->AddChild(std::move(content));
			}
		}
		return line;
	}

	bool UiTreeView::OnKeyEvent(const UiKeyEvent& event)
	{
		const std::size_t current{ GetSelection().GetCurrent() };
		if (event.pressed && current < _flat.Num())
		{
			const FlatRow& flat{ _flat[current] };
			if (event.key == Key::LeftArrow)
			{
				if (flat.hasChildren && IsExpanded(flat.node))
				{
					SetExpanded(flat.node, false);
				}
				else if (flat.parentRow != UiSelectionModel::npos)
				{
					GetSelection().Select(flat.parentRow);
					EnsureVisible(flat.parentRow);
				}
				return true;
			}
			if (event.key == Key::RightArrow)
			{
				if (flat.hasChildren && !IsExpanded(flat.node))
				{
					SetExpanded(flat.node, true);
				}
				else if (flat.hasChildren)
				{
					GetSelection().Select(current + 1);
					EnsureVisible(current + 1);
				}
				return true;
			}
		}
		return UiListView::OnKeyEvent(event);
	}
}
