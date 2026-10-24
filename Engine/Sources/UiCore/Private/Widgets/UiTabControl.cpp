#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiMenu.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiTabControl.h>

#include <cmath>

namespace zen::ui
{
	namespace
	{
		constexpr float kDragThreshold{ 4.0f };
		constexpr float kOverflowButtonWidth{ 24.0f };

		[[nodiscard]] UiFontDesc TabFont(const UiTabStyle& style) noexcept
		{
			UiFontDesc font{};
			font.size = style.fontSize;
			return font;
		}
	}

	//--- UiTabHeader

	UiTabHeader::UiTabHeader()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::Button);
	}

	UiTabControl* UiTabHeader::Owner() const noexcept
	{
		const UiWidget* const strip{ GetParent() };
		return strip != nullptr ? Cast<UiTabControl>(strip->GetParent()) : nullptr;
	}

	void UiTabHeader::SetTitle(const StringView title)
	{
		_title.Set(title);
		InvalidateLayout();
	}

	void UiTabHeader::SetClosable(const bool closable)
	{
		if (_closable == closable)
		{
			return;
		}
		_closable = closable;
		InvalidateLayout();
	}

	void UiTabHeader::SetStyle(const UiTabStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	void UiTabHeader::SetSelected(const bool selected)
	{
		if (_selected == selected)
		{
			return;
		}
		_selected = selected;
		InvalidatePaint();
	}

	UiRect UiTabHeader::GetCloseRect() const noexcept
	{
		if (!_closable)
		{
			return UiRect{};
		}
		const UiRect& rect{ GetArrangedRect() };
		const float size{ _style.closeSize };
		return UiRect{ rect.Right() - _style.headerPadding * 0.5f - size, rect.Center().GetY() - size * 0.5f, size, size };
	}

	void UiTabHeader::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiTabHeader::OnPointerLeave()
	{
		_hovered = false;
		_closeHovered = false;
		InvalidatePaint();
	}

	void UiTabHeader::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	void UiTabHeader::OnNavAccept()
	{
		if (UiTabControl* const owner{ Owner() })
		{
			owner->SelectTab(owner->IndexOfHeader(*this));
		}
	}

	Vector2f UiTabHeader::MeasureContent(const UiConstraints& /*constraints*/)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		const Vector2f text{ _title.Measure(provider, TabFont(_style), kUiUnbounded) };
		float width{ text.GetX() + _style.headerPadding * 2.0f + (_closable ? _style.closeSize + _style.headerPadding * 0.5f : 0.0f) };
		width = width < _style.headerMinWidth ? _style.headerMinWidth : (width > _style.headerMaxWidth ? _style.headerMaxWidth : width);
		return Vector2f{ width, _style.headerHeight };
	}

	bool UiTabHeader::OnPointerEvent(const UiPointerEvent& event)
	{
		UiTabControl* const owner{ Owner() };
		switch (event.type)
		{
		case UiPointerEventType::Move:
		{
			const bool closeHovered{ GetCloseRect().Contains(event.position) };
			if (closeHovered != _closeHovered)
			{
				_closeHovered = closeHovered;
				InvalidatePaint();
			}
			if (!_pressed || _pressedOnClose || owner == nullptr)
			{
				return _pressed;
			}
			if (!_dragging && std::fabs(event.position.GetX() - _pressPosition.GetX()) > kDragThreshold)
			{
				_dragging = true;
			}
			if (_dragging)
			{
				const std::size_t index{ owner->IndexOfHeader(*this) };
				const std::size_t target{ owner->GetStrip().FindSwapTarget(index, event.position.GetX()) };
				if (target != UiTabStrip::npos && target != index)
				{
					owner->MoveTab(index, target);
				}
			}
			return true;
		}
		case UiPointerEventType::Down:
			if (event.button != MouseButton::Left)
			{
				return false;
			}
			_pressed = true;
			_pressedOnClose = GetCloseRect().Contains(event.position);
			_pressPosition = event.position;
			if (!_pressedOnClose && owner != nullptr)
			{
				owner->SelectTab(owner->IndexOfHeader(*this));	// 押下で即選択(Chrome/VS と同じ)
			}
			return true;
		case UiPointerEventType::Up:
		{
			if (event.button != MouseButton::Left || !_pressed)
			{
				return false;
			}
			const bool wasDragging{ _dragging };
			const bool onClose{ _pressedOnClose && GetCloseRect().Contains(event.position) };
			_pressed = false;
			_pressedOnClose = false;
			_dragging = false;
			if (!wasDragging && onClose && owner != nullptr)
			{
				// 既定の閉じる(RemoveTab)はこの見出し自身を破棄する。再描画要求を先に出し、以後 this に触れない。
				InvalidatePaint();
				owner->RequestClose(owner->IndexOfHeader(*this));
				return true;
			}
			InvalidatePaint();
			return true;
		}
		default:
			return false;
		}
	}

	void UiTabHeader::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		UiDrawList& drawList{ context.DrawList() };
		const LinearColor& background{ _selected ? _style.headerSelected : (_hovered ? _style.headerHovered : _style.header) };
		drawList.AddRoundedBox(rect, UiCornerRadii{ _style.cornerRadius, _style.cornerRadius, 0.0f, 0.0f },
			context.ApplyOpacity(ToVertexColor(background)));
		if (_selected)
		{
			drawList.AddRect(UiRect{ rect.Left(), rect.Top(), rect.Width(), 2.0f }, context.ApplyOpacity(ToVertexColor(_style.accent)));
		}
		if (_focused)
		{
			drawList.AddBorder(rect, 1.0f, context.ApplyOpacity(ToVertexColor(_style.accent)), UiCornerRadii{ _style.cornerRadius });
		}
		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider != nullptr)
		{
			const UiRect inner{ rect.Deflate(UiMargin{ _style.headerPadding, 0.0f, _style.headerPadding + (_closable ? _style.closeSize : 0.0f), 0.0f }) };
			_title.Ensure(*provider, TabFont(_style), kUiUnbounded);
			const float textHeight{ _title.shaped.size.GetY() > 0.0f ? _title.shaped.size.GetY() : _style.fontSize };
			drawList.PushClipRect(inner);
			_title.Paint(context, Vector2f{ inner.Left(), rect.Top() + (rect.Height() - textHeight) * 0.5f },
				context.ApplyOpacity(ToVertexColor((_selected ? _style.textSelected : _style.text))));
			drawList.PopClipRect();
		}
		if (_closable)
		{
			// ×(2 本の線)。
			const UiRect close{ GetCloseRect() };
			const UiRect glyph{ close.Deflate(UiMargin{ close.Width() * 0.28f }) };
			const uint32_t color{ context.ApplyOpacity(ToVertexColor((_closeHovered ? _style.closeHovered : _style.close))) };
			drawList.AddLine(Vector2f{ glyph.Left(), glyph.Top() }, Vector2f{ glyph.Right(), glyph.Bottom() }, 1.5f, color);
			drawList.AddLine(Vector2f{ glyph.Right(), glyph.Top() }, Vector2f{ glyph.Left(), glyph.Bottom() }, 1.5f, color);
		}
	}

	//--- UiTabStrip

	UiTabStrip::UiTabStrip()
	{
		SetVisibility(UiVisibility::Visible);	// 帯の空き領域とオーバーフローボタンは自分が受ける
	}

	UiTabControl* UiTabStrip::Owner() const noexcept
	{
		return Cast<UiTabControl>(GetParent());
	}

	void UiTabStrip::SetStyle(const UiTabStyle& style)
	{
		_style = style;
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (UiTabHeader* const header{ Cast<UiTabHeader>(child.get()) })
			{
				header->SetStyle(style);
			}
		}
		InvalidateLayout();
	}

	void UiTabStrip::MoveHeader(const std::size_t index, const std::size_t toIndex)
	{
		if (index >= _children.Num() || toIndex >= _children.Num() || index == toIndex)
		{
			return;
		}
		std::unique_ptr<UiWidget> moved{ std::move(_children[index]) };
		_children.RemoveAt(index);
		_children.Insert(toIndex, std::move(moved));
		InvalidateLayout();
	}

	std::size_t UiTabStrip::FindSwapTarget(const std::size_t index, const float x) const noexcept
	{
		if (index >= _children.Num())
		{
			return npos;
		}
		if (index > 0)
		{
			const UiRect& prev{ _children[index - 1]->GetArrangedRect() };
			if (!prev.IsEmpty() && x < prev.Center().GetX())
			{
				return index - 1;
			}
		}
		if (index + 1 < _children.Num())
		{
			const UiRect& next{ _children[index + 1]->GetArrangedRect() };
			if (!next.IsEmpty() && x > next.Center().GetX())
			{
				return index + 1;
			}
		}
		return npos;
	}

	Vector2f UiTabStrip::MeasureContent(const UiConstraints& /*constraints*/)
	{
		float width{ 0.0f };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			width += child->Measure(UiConstraints::Loose(Vector2f{ kUiUnbounded, kUiUnbounded })).GetX();
		}
		return Vector2f{ width, _style.headerHeight };
	}

	void UiTabStrip::ArrangeContent(const UiRect& finalRect)
	{
		// 左から詰め、収まらない見出しは空矩形(非表示・非ヒット)。収まらないものがあれば右端にボタン。
		float total{ 0.0f };
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			total += child->GetDesiredSize().GetX();
		}
		const bool overflow{ total > finalRect.Width() };
		const float limit{ finalRect.Right() - (overflow ? kOverflowButtonWidth : 0.0f) };
		float x{ finalRect.Left() };
		_overflowCount = 0;
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			const float width{ child->GetDesiredSize().GetX() };
			if (x + width > limit + 0.01f)
			{
				++_overflowCount;
				child->Arrange(UiRect{ Vector2f{ limit, finalRect.Top() }, Vector2f{} });
				continue;
			}
			child->Arrange(UiRect{ x, finalRect.Top(), width, finalRect.Height() });
			x += width;
		}
		_overflowButton = overflow ? UiRect{ limit, finalRect.Top(), kOverflowButtonWidth, finalRect.Height() } : UiRect{};
	}

	void UiTabStrip::PaintContent(UiPaintContext& context)
	{
		context.DrawList().AddRect(GetArrangedRect(), context.ApplyOpacity(ToVertexColor(_style.strip)));
	}

	void UiTabStrip::PaintPostChildren(UiPaintContext& context)
	{
		if (_overflowCount == 0)
		{
			return;
		}
		// "▾" 相当の下向き山形。
		const Vector2f center{ _overflowButton.Center() };
		const float half{ 4.0f };
		const uint32_t color{ context.ApplyOpacity(ToVertexColor(_style.text)) };
		context.DrawList().AddLine(Vector2f{ center.GetX() - half, center.GetY() - half * 0.5f }, Vector2f{ center.GetX(), center.GetY() + half * 0.5f }, 1.5f, color);
		context.DrawList().AddLine(Vector2f{ center.GetX(), center.GetY() + half * 0.5f }, Vector2f{ center.GetX() + half, center.GetY() - half * 0.5f }, 1.5f, color);
	}

	bool UiTabStrip::OnPointerEvent(const UiPointerEvent& event)
	{
		if (event.type == UiPointerEventType::Down && event.button == MouseButton::Left
			&& _overflowCount > 0 && _overflowButton.Contains(event.position))
		{
			if (UiTabControl* const owner{ Owner() })
			{
				owner->OpenOverflowMenu(_overflowButton);
			}
			return true;
		}
		return false;
	}

	//--- UiTabControl

	UiTabControl::UiTabControl()
	{
		SetVisibility(UiVisibility::SelfHitTestInvisible);
		std::unique_ptr<UiTabStrip> strip{ std::make_unique<UiTabStrip>() };
		_strip = strip.get();
		SetParent(*strip, this);
		_children.Add(std::move(strip));
	}

	std::size_t UiTabControl::AddTab(const StringView title, std::unique_ptr<UiWidget> content, const bool closable)
	{
		ZEN_ASSERT(!IsMounted());	// マウント後の追加は UiForEach/UiShow 方式(後続)
		std::unique_ptr<UiTabHeader> header{ std::make_unique<UiTabHeader>() };
		header->SetTitle(title);
		header->SetClosable(closable);
		header->SetStyle(_style);
		_strip->AddChild(std::move(header));

		std::unique_ptr<UiOverlay> page{ std::make_unique<UiOverlay>() };
		if (content != nullptr)
		{
			content->SetAnchors(UiAnchorPreset::Fill);
			page->AddChild(std::move(content));
		}
		SetParent(*page, this);
		_children.Add(std::move(page));
		const std::size_t index{ GetTabCount() - 1 };
		ApplySelection();
		InvalidateLayout();
		return index;
	}

	void UiTabControl::AddChildFromData(std::unique_ptr<UiWidget> child)
	{
		// タイトルを先に取る(同じ呼び出しの引数で child をムーブすると、評価順しだいで null を読む)。
		const String title{ child->GetSemanticName() };
		AddTab(title.ToView(), std::move(child));
	}

	void UiTabControl::RemoveTab(const std::size_t index)
	{
		if (index >= GetTabCount())
		{
			return;
		}
		UiWidget& page{ *_children[index + 1] };
		if (page.IsMounted())
		{
			page.Unmount();
		}
		_children.RemoveAt(index + 1);
		_strip->RemoveChildAt(index);
		if (_selected >= GetTabCount())
		{
			_selected = GetTabCount() > 0 ? GetTabCount() - 1 : 0;
		}
		else if (index < _selected)
		{
			--_selected;
		}
		ApplySelection();
		InvalidateLayout();
	}

	void UiTabControl::MoveTab(const std::size_t from, const std::size_t to)
	{
		if (from >= GetTabCount() || to >= GetTabCount() || from == to)
		{
			return;
		}
		std::unique_ptr<UiWidget> page{ std::move(_children[from + 1]) };
		_children.RemoveAt(from + 1);
		_children.Insert(to + 1, std::move(page));
		_strip->MoveHeader(from, to);
		if (_selected == from)
		{
			_selected = to;
		}
		else if (from < _selected && to >= _selected)
		{
			--_selected;
		}
		else if (from > _selected && to <= _selected)
		{
			++_selected;
		}
		ApplySelection();
		InvalidateLayout();
		_onReordered.ExecuteIfBound(from, to);
	}

	UiWidget* UiTabControl::GetTabContent(const std::size_t index) const noexcept
	{
		if (index >= GetTabCount())
		{
			return nullptr;
		}
		const UiChildList pageChildren{ _children[index + 1]->GetChildren() };
		return pageChildren.empty() ? nullptr : pageChildren[0];
	}

	UiTabHeader* UiTabControl::GetTabHeader(const std::size_t index) const noexcept
	{
		return index < GetTabCount() ? Cast<UiTabHeader>(_strip->GetChildren()[index]) : nullptr;
	}

	std::size_t UiTabControl::IndexOfHeader(const UiTabHeader& header) const noexcept
	{
		const UiChildList headers{ _strip->GetChildren() };
		for (std::size_t i{ 0 }; i < headers.size(); ++i)
		{
			if (headers[i] == &header)
			{
				return i;
			}
		}
		return UiTabStrip::npos;
	}

	void UiTabControl::SelectTab(const std::size_t index)
	{
		if (index >= GetTabCount() || index == _selected)
		{
			return;
		}
		_selected = index;
		ApplySelection();
		InvalidateLayout();
		_onSelectionChanged.ExecuteIfBound(_selected);
	}

	void UiTabControl::ApplySelection()
	{
		for (std::size_t i{ 0 }; i < GetTabCount(); ++i)
		{
			_children[i + 1]->SetVisibility(i == _selected ? UiVisibility::SelfHitTestInvisible : UiVisibility::Collapsed);
			if (UiTabHeader* const header{ GetTabHeader(i) })
			{
				header->SetSelected(i == _selected);
			}
		}
	}

	void UiTabControl::SetStyle(const UiTabStyle& style)
	{
		_style = style;
		_strip->SetStyle(style);
		InvalidateLayout();
	}

	void UiTabControl::RequestClose(const std::size_t index)
	{
		if (_onCloseRequested.IsBound())
		{
			_onCloseRequested.Execute(index);
		}
		else
		{
			RemoveTab(index);
		}
	}

	void UiTabControl::OpenOverflowMenu(const UiRect& anchor)
	{
		UiRoot* const root{ GetRoot() };
		if (root == nullptr)
		{
			return;
		}
		std::unique_ptr<UiMenu> menu{ std::make_unique<UiMenu>() };
		const UiWidgetHandle self{ GetHandle() };
		for (std::size_t i{ 0 }; i < GetTabCount(); ++i)
		{
			std::unique_ptr<UiMenuItem> item{ std::make_unique<UiMenuItem>() };
			item->SetLabel(GetTabHeader(i)->GetTitle());
			item->SetCheckable(true);
			item->SetChecked(i == _selected);
			item->SetOnToggle(TDelegate<void(bool)>::CreateLambda([self, i](const bool)
			{
				if (UiTabControl* const control{ Cast<UiTabControl>(UiWidget::Resolve(self)) })
				{
					control->SelectTab(i);
				}
			}));
			menu->AddItem(std::move(item));
		}
		UiMenu::Open(*root, std::move(menu), anchor, UiPopupPlacement::Below);
	}

	bool UiTabControl::OnKeyEvent(const UiKeyEvent& event)
	{
		// Ctrl+Tab / Ctrl+Shift+Tab でタブ巡回(フォーカスが配下にあるとき、バブリングで届く)。
		if (event.pressed && event.key == Key::Tab && event.Ctrl() && GetTabCount() > 0)
		{
			const std::size_t count{ GetTabCount() };
			SelectTab(event.Shift() ? (_selected + count - 1) % count : (_selected + 1) % count);
			return true;
		}
		return false;
	}

	Vector2f UiTabControl::MeasureContent(const UiConstraints& constraints)
	{
		const Vector2f strip{ _strip->Measure(UiConstraints::Loose(Vector2f{ constraints.max.GetX(), _style.headerHeight })) };
		Vector2f page{};
		if (_selected < GetTabCount())
		{
			const Vector2f available{
				constraints.max.GetX(),
				constraints.HasBoundedHeight() ? (constraints.max.GetY() - strip.GetY() > 0.0f ? constraints.max.GetY() - strip.GetY() : 0.0f) : kUiUnbounded };
			page = _children[_selected + 1]->Measure(UiConstraints::Loose(available));
		}
		return Vector2f{ strip.GetX() > page.GetX() ? strip.GetX() : page.GetX(), strip.GetY() + page.GetY() };
	}

	void UiTabControl::ArrangeContent(const UiRect& finalRect)
	{
		const float stripHeight{ _style.headerHeight };
		_strip->Arrange(UiRect{ finalRect.Left(), finalRect.Top(), finalRect.Width(), stripHeight });
		const UiRect pageRect{ finalRect.Left(), finalRect.Top() + stripHeight, finalRect.Width(),
			finalRect.Height() - stripHeight > 0.0f ? finalRect.Height() - stripHeight : 0.0f };
		for (std::size_t i{ 0 }; i < GetTabCount(); ++i)
		{
			if (i == _selected)
			{
				_children[i + 1]->Arrange(pageRect);
			}
		}
	}

	void UiTabControl::PaintContent(UiPaintContext& context)
	{
		// 選択見出しと同色の下地(見出しとページが繋がって見える)。
		const UiRect& rect{ GetArrangedRect() };
		context.DrawList().AddRect(UiRect{ rect.Left(), rect.Top() + _style.headerHeight, rect.Width(), 2.0f },
			context.ApplyOpacity(ToVertexColor(_style.headerSelected)));
	}
}
