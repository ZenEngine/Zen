#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiComboBox.h>
#include <ZnUiCore/Widgets/UiListView.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiTextBox.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] char8_t Lower(const char8_t c) noexcept
		{
			return c >= u8'A' && c <= u8'Z' ? static_cast<char8_t>(c + 32) : c;
		}

		/** ASCII 大文字小文字を無視した部分一致(非 ASCII はバイト一致)。 */
		[[nodiscard]] bool ContainsIgnoreCase(const StringView haystack, const StringView needle) noexcept
		{
			if (needle.IsEmpty())
			{
				return true;
			}
			if (needle.Len() > haystack.Len())
			{
				return false;
			}
			for (std::size_t i{ 0 }; i + needle.Len() <= haystack.Len(); ++i)
			{
				bool match{ true };
				for (std::size_t j{ 0 }; j < needle.Len(); ++j)
				{
					if (Lower(haystack[i + j]) != Lower(needle[j]))
					{
						match = false;
						break;
					}
				}
				if (match)
				{
					return true;
				}
			}
			return false;
		}
	}

	UiComboBox::UiComboBox()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::Button);
	}

	void UiComboBox::SetItems(const Span<const StringView> items)
	{
		_items.Reset();
		for (const StringView item : items)
		{
			_items.Add(String{ item });
		}
		if (_selected != npos && _selected >= _items.Num())
		{
			_selected = npos;
		}
		_label.Set(GetSelectedText());
		InvalidateLayout();
	}

	void UiComboBox::AddItem(const StringView item)
	{
		_items.Add(String{ item });
		InvalidateLayout();
	}

	void UiComboBox::ClearItems()
	{
		_items.Reset();
		_selected = npos;
		_label.Set(StringView{});
		InvalidateLayout();
	}

	void UiComboBox::SetSelectedIndex(const std::size_t index)
	{
		const std::size_t clamped{ index < _items.Num() ? index : npos };
		if (_selected == clamped)
		{
			return;
		}
		_selected = clamped;
		_label.Set(GetSelectedText());
		InvalidatePaint();
	}

	void UiComboBox::SelectInteractive(const std::size_t index)
	{
		const std::size_t before{ _selected };
		SetSelectedIndex(index);
		if (_selected != before)
		{
			_onSelectionChanged.ExecuteIfBound(_selected);
		}
	}

	void UiComboBox::SetPlaceholder(const StringView text)
	{
		_placeholder = text;
		InvalidatePaint();
	}

	void UiComboBox::SetStyle(const UiComboBoxStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	bool UiComboBox::IsOpen() const noexcept
	{
		return _popup != kUiPopupNone && GetRoot() != nullptr && GetRoot()->IsPopupOpen(_popup);
	}

	void UiComboBox::ApplyFilter(const StringView filter)
	{
		_filtered.Reset();
		for (std::size_t i{ 0 }; i < _items.Num(); ++i)
		{
			if (ContainsIgnoreCase(_items[i].ToView(), filter))
			{
				_filtered.Add(i);
			}
		}
		if (UiListView* const list{ Cast<UiListView>(UiWidget::Resolve(_list)) })
		{
			list->SetItemCount(_filtered.Num());
			list->Refresh();
			// 現在の選択が残っていればそこへ、無ければ先頭へ。
			for (std::size_t i{ 0 }; i < _filtered.Num(); ++i)
			{
				if (_filtered[i] == _selected)
				{
					list->GetSelection().Select(i);
					list->EnsureVisible(i);
					return;
				}
			}
			if (!_filtered.IsEmpty())
			{
				list->GetSelection().SetCurrent(0);
			}
		}
	}

	void UiComboBox::Open()
	{
		UiRoot* const root{ GetRoot() };
		if (root == nullptr || IsOpen() || _items.IsEmpty())
		{
			return;
		}
		const UiWidgetHandle self{ GetHandle() };
		const auto choose{ [self](const std::size_t filteredIndex)
		{
			UiComboBox* const combo{ Cast<UiComboBox>(UiWidget::Resolve(self)) };
			if (combo == nullptr || filteredIndex >= combo->_filtered.Num())
			{
				return;
			}
			combo->SelectInteractive(combo->_filtered[filteredIndex]);
			combo->Close();
		} };

		std::unique_ptr<UiPopup> frame{ std::make_unique<UiPopup>() };
		UiPopupStyle frameStyle{};
		frameStyle.padding = UiMargin{ 2.0f };
		frame->SetStyle(frameStyle);

		std::unique_ptr<UiStackPanel> column{ std::make_unique<UiStackPanel>() };
		column->SetDirection(UiStackDirection::Vertical);
		column->SetSpacing(2.0f);
		const float width{ GetArrangedRect().Width() - 4.0f };

		const bool searchable{ _items.Num() >= _style.searchThreshold };
		if (searchable)
		{
			std::unique_ptr<UiTextBox> search{ std::make_unique<UiTextBox>() };
			search->SetPlaceholder(u8"検索…");
			search->SetFontSize(_style.fontSize - 2.0f);
			search->SetPreferredSize(Vector2f{ width, 0.0f });
			search->SetOnTextChanged(TDelegate<void(StringView)>::CreateLambda([self](const StringView text)
			{
				if (UiComboBox* const combo{ Cast<UiComboBox>(UiWidget::Resolve(self)) })
				{
					combo->ApplyFilter(text);
				}
			}));
			// 検索欄の Enter = 先頭候補を選ぶ。
			search->SetOnSubmit(TDelegate<void(StringView)>::CreateLambda([self, choose](const StringView)
			{
				if (UiComboBox* const combo{ Cast<UiComboBox>(UiWidget::Resolve(self)) })
				{
					if (UiListView* const list{ Cast<UiListView>(UiWidget::Resolve(combo->_list)) })
					{
						const std::size_t current{ list->GetSelection().GetCurrent() };
						choose(current != UiSelectionModel::npos ? current : 0);
					}
				}
			}));
			column->AddChild(std::move(search));
		}

		std::unique_ptr<UiListView> list{ std::make_unique<UiListView>() };
		UiListStyle listStyle{};
		listStyle.rowHeight = _style.rowHeight;
		listStyle.background = LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.0f);
		listStyle.border = LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.0f);
		listStyle.focusBorder = LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.0f);
		list->SetStyle(listStyle);
		list->SetSelectionMode(UiSelectionMode::Single);
		const float fontSize{ _style.fontSize };
		const float padding{ _style.padding };
		list->SetRowFactory(UiRowFactory::CreateLambda([self, fontSize, padding](const std::size_t filteredIndex) -> std::unique_ptr<UiWidget>
		{
			UiComboBox* const combo{ Cast<UiComboBox>(UiWidget::Resolve(self)) };
			if (combo == nullptr || filteredIndex >= combo->_filtered.Num())
			{
				return nullptr;
			}
			std::unique_ptr<UiTextBlock> text{ std::make_unique<UiTextBlock>() };
			text->SetText(combo->_items[combo->_filtered[filteredIndex]].ToView());
			text->SetFontSize(fontSize);
			text->SetMargin(UiMargin{ padding, 4.0f, padding, 0.0f });
			return text;
		}));
		list->SetOnItemClicked(TDelegate<void(std::size_t)>::CreateLambda(choose));
		list->SetOnActivated(TDelegate<void(std::size_t)>::CreateLambda(choose));
		const std::size_t visible{ _items.Num() < _style.maxVisibleRows ? _items.Num() : _style.maxVisibleRows };
		list->SetPreferredSize(Vector2f{ width, static_cast<float>(visible) * _style.rowHeight });
		_list = list->GetHandle();
		column->AddChild(std::move(list));
		frame->AddChild(std::move(column));

		UiPopupOptions options{};
		options.anchor = GetArrangedRect();
		options.anchorWidget = GetHandle();
		options.placement = UiPopupPlacement::Below;
		options.offset = Vector2f{ 0.0f, 2.0f };
		options.modal = true;
		options.lightDismiss = true;
		_popup = root->OpenPopup(std::move(frame), options);
		ApplyFilter(StringView{});
		if (!searchable)
		{
			// 検索欄が無ければリストにフォーカス(↑↓ Enter が効く)。
			root->GetInputDispatcher().GetFocusManager().SetFocus(UiWidget::Resolve(_list));
		}
		InvalidatePaint();
	}

	void UiComboBox::Close()
	{
		if (_popup != kUiPopupNone && GetRoot() != nullptr)
		{
			GetRoot()->ClosePopup(_popup);
		}
		_popup = kUiPopupNone;
		_list = UiWidgetHandle{};
		InvalidatePaint();
	}

	bool UiComboBox::OnKeyEvent(const UiKeyEvent& event)
	{
		if (!event.pressed || IsOpen())
		{
			return false;
		}
		switch (event.key)
		{
		case Key::UpArrow:
			if (_selected != npos && _selected > 0)
			{
				SelectInteractive(_selected - 1);
			}
			return true;
		case Key::DownArrow:
			if (_selected == npos)
			{
				SelectInteractive(0);
			}
			else if (_selected + 1 < _items.Num())
			{
				SelectInteractive(_selected + 1);
			}
			return true;
		case Key::Space:
		case Key::Enter:
			Open();
			return true;
		default:
			return false;
		}
	}

	void UiComboBox::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiComboBox::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	void UiComboBox::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	bool UiComboBox::OnPointerEvent(const UiPointerEvent& event)
	{
		if (event.type == UiPointerEventType::Down && event.button == MouseButton::Left)
		{
			if (IsOpen())
			{
				Close();
			}
			else
			{
				Open();
			}
			return true;
		}
		return event.type == UiPointerEventType::Up;
	}

	Vector2f UiComboBox::MeasureContent(const UiConstraints& constraints)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		UiFontDesc font{};
		font.size = _style.fontSize;
		float widest{ 0.0f };
		if (provider != nullptr)
		{
			for (const String& item : _items)
			{
				const float width{ provider->MeasureText(item.ToView(), font, kUiUnbounded).GetX() };
				widest = width > widest ? width : widest;
			}
		}
		float width{ widest + _style.padding * 2.0f + 24.0f };
		width = width < 120.0f ? 120.0f : width;
		if (constraints.HasBoundedWidth() && width > constraints.max.GetX())
		{
			width = constraints.max.GetX();
		}
		return Vector2f{ width, _style.height };
	}

	void UiComboBox::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		UiDrawList& drawList{ context.DrawList() };
		UiBoxEffects effects{};
		effects.borderThickness = 1.0f;
		effects.borderColor = context.ApplyOpacity(ToVertexColor((_focused ? _style.focusBorder : _style.border)));
		const LinearColor& background{ _hovered || IsOpen() ? _style.backgroundHovered : _style.background };
		drawList.AddRoundedBox(rect, UiCornerRadii{ _style.cornerRadius }, context.ApplyOpacity(ToVertexColor(background)), effects);

		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider != nullptr)
		{
			UiFontDesc font{};
			font.size = _style.fontSize;
			const bool empty{ _selected == npos };
			if (empty)
			{
				_label.Set(_placeholder.ToView());
			}
			_label.Ensure(*provider, font, kUiUnbounded);
			const float textHeight{ _label.shaped.size.GetY() > 0.0f ? _label.shaped.size.GetY() : _style.fontSize };
			drawList.PushClipRect(rect.Deflate(UiMargin{ _style.padding, 0.0f, _style.padding + 20.0f, 0.0f }));
			_label.Paint(context, Vector2f{ rect.Left() + _style.padding, rect.Top() + (rect.Height() - textHeight) * 0.5f },
				context.ApplyOpacity(ToVertexColor((empty ? _style.placeholder : _style.text))));
			drawList.PopClipRect();
		}
		// ▼(山形)
		const Vector2f center{ rect.Right() - _style.padding - 5.0f, rect.Center().GetY() };
		const float half{ 4.0f };
		const uint32_t arrow{ context.ApplyOpacity(ToVertexColor(_style.arrow)) };
		drawList.AddLine(Vector2f{ center.GetX() - half, center.GetY() - half * 0.5f }, Vector2f{ center.GetX(), center.GetY() + half * 0.5f }, 1.5f, arrow);
		drawList.AddLine(Vector2f{ center.GetX(), center.GetY() + half * 0.5f }, Vector2f{ center.GetX() + half, center.GetY() - half * 0.5f }, 1.5f, arrow);
	}
}
