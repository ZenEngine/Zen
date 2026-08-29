#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiMenu.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] UiFontDesc MenuFont(const UiMenuStyle& style) noexcept
		{
			UiFontDesc font{};
			font.size = style.fontSize;
			return font;
		}
	}

	//--- UiMenuItem

	UiMenuItem::UiMenuItem()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::Button);
	}

	void UiMenuItem::SetLabel(const StringView label)
	{
		_label.Set(label);
		InvalidateLayout();
	}

	void UiMenuItem::SetShortcut(const StringView shortcut)
	{
		_shortcut.Set(shortcut);
		InvalidateLayout();
	}

	void UiMenuItem::SetChecked(const bool checked)
	{
		if (_checked == checked)
		{
			return;
		}
		_checked = checked;
		InvalidatePaint();
	}

	void UiMenuItem::SetStyle(const UiMenuStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	std::unique_ptr<UiMenu> UiMenuItem::CreateSubMenu() const
	{
		return _subMenu.IsBound() ? _subMenu.Execute() : nullptr;
	}

	UiMenu* UiMenuItem::OwnerMenu() const noexcept
	{
		return Cast<UiMenu>(GetParent());
	}

	void UiMenuItem::SetCommand(const UiCommandId id)
	{
		_command = id;
		if (IsMounted())
		{
			ResolveCommandState();
		}
	}

	void UiMenuItem::OnMounted()
	{
		ResolveCommandState();
	}

	void UiMenuItem::ResolveCommandState()
	{
		UiRoot* const root{ GetRoot() };
		if (root == nullptr || _command == UiCommandId{})
		{
			return;
		}
		// 定義(ラベル/説明)と割り当て(表記)。
		if (const UiCommandRegistry* const registry{ root->GetCommandRegistry() })
		{
			if (const UiCommandDesc* const desc{ registry->Find(_command) })
			{
				if (_label.text.IsEmpty())
				{
					_label.Set(desc->label.ToView());
				}
				if (GetToolTip().IsEmpty())
				{
					SetToolTip(desc->description.ToView());
				}
			}
			const InputChord chord{ registry->FindChord(_command) };
			if (chord.key != Key::Unknown && _shortcut.text.IsEmpty())
			{
				String text;
				UiChordToString(chord, text);
				_shortcut.Set(text.ToView());
			}
		}
		// 文脈の状態(開いた時点で静的に写す=メニューは開くたびに作る)。
		// 注意: メニューはモーダルで先頭項目へフォーカスが移る前に解決する(OnMounted は PushModal より前)。
		const UiCommandRouter& router{ root->GetCommandRouter() };
		SetEnabled(router.CanExecute(_command));
		if (router.HasCheck(_command))
		{
			_checkable = true;
			_checked = router.IsChecked(_command);
		}
		InvalidateLayout();
	}

	void UiMenuItem::Activate()
	{
		if (!IsEnabledInHierarchy())
		{
			return;
		}
		UiMenu* const menu{ OwnerMenu() };
		if (HasSubMenu())
		{
			if (menu != nullptr)
			{
				menu->OpenSubMenu(*this);
			}
			return;
		}
		UiRoot* const root{ GetRoot() };
		if (_command != UiCommandId{} && root != nullptr)
		{
			// コマンド: 連鎖を閉じてから(フォーカスが開く前の文脈へ戻ってから)実行する。
			UiMenu::CloseChain(*root);
			(void)root->GetCommandRouter().Dispatch(_command);
			return;
		}
		if (_checkable)
		{
			_checked = !_checked;
			InvalidatePaint();
			_onToggle.ExecuteIfBound(_checked);
		}
		_onActivate.ExecuteIfBound();
		if (root != nullptr)
		{
			UiMenu::CloseChain(*root);
		}
	}

	void UiMenuItem::OnPointerEnter()
	{
		// ホバー = 選択(キーボード操作がここから続く)。サブメニューはホバーで開き、他の項目のホバーで閉じる。
		if (GetRoot() == nullptr || !IsEnabledInHierarchy())
		{
			return;
		}
		UiMenu* const menu{ OwnerMenu() };
		if (menu != nullptr && (!HasSubMenu() || menu->GetSubMenuItem() != this))
		{
			menu->CloseSubMenu();	// 先に閉じる(閉じる際のフォーカス復元より後に、自分へフォーカスを置く)
		}
		GetRoot()->GetInputDispatcher().GetFocusManager().SetFocus(this);
		if (menu != nullptr && HasSubMenu())
		{
			menu->OpenSubMenu(*this);
		}
	}

	bool UiMenuItem::IsHighlighted() const noexcept
	{
		if (_focused || _pressed)
		{
			return true;
		}
		const UiMenu* const menu{ OwnerMenu() };
		return menu != nullptr && menu->GetSubMenuItem() == this;
	}

	void UiMenuItem::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	void UiMenuItem::OnNavAccept()
	{
		Activate();
	}

	bool UiMenuItem::OnPointerEvent(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				_pressed = true;
				return true;
			}
			return false;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left && _pressed)
			{
				_pressed = false;
				if (GetArrangedRect().Contains(event.position))
				{
					Activate();
				}
				return true;
			}
			return false;
		default:
			return false;
		}
	}

	Vector2f UiMenuItem::MeasureContent(const UiConstraints& /*constraints*/)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		const UiFontDesc font{ MenuFont(_style) };
		const Vector2f label{ _label.Measure(provider, font, kUiUnbounded) };
		const Vector2f shortcut{ _shortcut.Measure(provider, font, kUiUnbounded) };
		float width{ _style.leftGutter + label.GetX() + _style.rightGutter };
		if (shortcut.GetX() > 0.0f)
		{
			width += _style.shortcutGap + shortcut.GetX();
		}
		return Vector2f{ width > _style.minWidth ? width : _style.minWidth, _style.itemHeight };
	}

	void UiMenuItem::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const bool enabled{ IsEnabledInHierarchy() };
		UiDrawList& drawList{ context.DrawList() };
		if (enabled && IsHighlighted())
		{
			drawList.AddRoundedRect(rect.Deflate(UiMargin{ 2.0f, 1.0f, 2.0f, 1.0f }), _style.cornerRadius,
				context.ApplyOpacity(_style.itemHighlight.ToRgba8()));
		}
		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider == nullptr)
		{
			return;
		}
		const UiFontDesc font{ MenuFont(_style) };
		_label.Ensure(*provider, font, kUiUnbounded);
		const float textHeight{ _label.shaped.size.GetY() > 0.0f ? _label.shaped.size.GetY() : _style.fontSize };
		const float textTop{ rect.Top() + (rect.Height() - textHeight) * 0.5f };
		const uint32_t textColor{ context.ApplyOpacity((enabled ? _style.text : _style.disabledText).ToRgba8()) };
		_label.Paint(context, Vector2f{ rect.Left() + _style.leftGutter, textTop }, textColor);

		if (!_shortcut.text.IsEmpty())
		{
			_shortcut.Ensure(*provider, font, kUiUnbounded);
			const float x{ rect.Right() - _style.rightGutter - _shortcut.shaped.size.GetX() };
			_shortcut.Paint(context, Vector2f{ x, textTop }, context.ApplyOpacity(_style.shortcut.ToRgba8()));
		}
		if (_checkable && _checked)
		{
			// チェック: 左ガター中央の小さな角丸ボックス(フォント非依存)。
			const float size{ _style.fontSize * 0.5f };
			const Vector2f center{ rect.Left() + _style.leftGutter * 0.5f, rect.Center().GetY() };
			drawList.AddRoundedRect(UiRect{ center.GetX() - size * 0.5f, center.GetY() - size * 0.5f, size, size }, 2.0f,
				context.ApplyOpacity(_style.check.ToRgba8()));
		}
		if (HasSubMenu())
		{
			// サブメニュー矢印(右向き山形)。
			const float half{ _style.fontSize * 0.2f };
			const Vector2f tip{ rect.Right() - _style.rightGutter * 0.5f + half * 0.5f, rect.Center().GetY() };
			const uint32_t color{ context.ApplyOpacity((enabled ? _style.shortcut : _style.disabledText).ToRgba8()) };
			drawList.AddLine(Vector2f{ tip.GetX() - half, tip.GetY() - half }, tip, 1.5f, color);
			drawList.AddLine(tip, Vector2f{ tip.GetX() - half, tip.GetY() + half }, 1.5f, color);
		}
	}

	//--- UiMenuSeparator

	void UiMenuSeparator::SetStyle(const UiMenuStyle& style)
	{
		_color = style.separator;
		InvalidatePaint();
	}

	Vector2f UiMenuSeparator::MeasureContent(const UiConstraints& /*constraints*/)
	{
		return Vector2f{ 0.0f, 7.0f };
	}

	void UiMenuSeparator::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		context.DrawList().AddRect(UiRect{ rect.Left() + 8.0f, rect.Center().GetY() - 0.5f, rect.Width() - 16.0f, 1.0f },
			context.ApplyOpacity(_color.ToRgba8()));
	}

	//--- UiMenu

	UiMenu::UiMenu()
	{
		SetDirection(UiStackDirection::Vertical);
		SetSpacing(0.0f);
	}

	UiMenuItem& UiMenu::AddItem(std::unique_ptr<UiMenuItem> item)
	{
		item->SetStyle(_style);
		item->SetCrossAlignment(UiAlignment::Stretch);
		return static_cast<UiMenuItem&>(AddChild(std::move(item)));
	}

	void UiMenu::AddSeparator()
	{
		std::unique_ptr<UiMenuSeparator> separator{ std::make_unique<UiMenuSeparator>() };
		separator->SetStyle(_style);
		separator->SetCrossAlignment(UiAlignment::Stretch);
		AddChild(std::move(separator));
	}

	void UiMenu::SetStyle(const UiMenuStyle& style)
	{
		_style = style;
		for (const std::unique_ptr<UiWidget>& child : GetChildren())
		{
			if (UiMenuItem* const item{ Cast<UiMenuItem>(child.get()) })
			{
				item->SetStyle(style);
			}
			else if (UiMenuSeparator* const separator{ Cast<UiMenuSeparator>(child.get()) })
			{
				separator->SetStyle(style);
			}
		}
		InvalidateLayout();
	}

	Vector2f UiMenu::MeasureContent(const UiConstraints& constraints)
	{
		const Vector2f size{ UiStackPanel::MeasureContent(constraints) };
		return Vector2f{ size.GetX() > _style.minWidth ? size.GetX() : _style.minWidth, size.GetY() };
	}

	UiPopupId UiMenu::Open(UiRoot& root, std::unique_ptr<UiMenu> menu, const UiRect& anchor, const UiPopupPlacement placement)
	{
		std::unique_ptr<UiPopup> frame{ std::make_unique<UiPopup>() };
		frame->SetDismissClosesGroup(true);	// 外側クリックは連鎖全体を閉じる(Escape は 1 段)
		frame->AddChild(std::move(menu));
		UiPopupOptions options{};
		options.anchor = anchor;
		options.placement = placement;
		options.group = kUiPopupGroupMenu;
		options.modal = true;
		options.lightDismiss = true;
		return root.OpenPopup(std::move(frame), options);
	}

	UiPopupId UiMenu::Open(UiRoot& root, std::unique_ptr<UiMenu> menu, const UiWidget& anchor, const UiPopupPlacement placement,
		const UiWidget* const hitPassThrough, const bool joinParentModal)
	{
		std::unique_ptr<UiPopup> frame{ std::make_unique<UiPopup>() };
		frame->SetDismissClosesGroup(true);
		frame->AddChild(std::move(menu));
		UiPopupOptions options{};
		options.anchor = anchor.GetArrangedRect();
		options.anchorWidget = anchor.GetHandle();
		if (hitPassThrough != nullptr)
		{
			options.hitPassThrough = hitPassThrough->GetHandle();
		}
		options.placement = placement;
		options.group = kUiPopupGroupMenu;
		options.modal = true;
		options.joinTopModal = joinParentModal;
		options.lightDismiss = true;
		return root.OpenPopup(std::move(frame), options);
	}

	void UiMenu::CloseChain(UiRoot& root)
	{
		root.ClosePopupGroup(kUiPopupGroupMenu);
	}

	bool UiMenu::IsSubMenuOpen() const noexcept
	{
		return _subMenuPopup != kUiPopupNone && GetRoot() != nullptr && GetRoot()->IsPopupOpen(_subMenuPopup);
	}

	void UiMenu::OpenSubMenu(UiMenuItem& item)
	{
		if (IsSubMenuOpen() && _subMenuItem == &item)
		{
			return;
		}
		CloseSubMenu();
		UiRoot* const root{ GetRoot() };
		if (root == nullptr)
		{
			return;
		}
		std::unique_ptr<UiMenu> subMenu{ item.CreateSubMenu() };
		if (subMenu == nullptr)
		{
			return;
		}
		subMenu->_parentMenu = this;
		// 枠のパディング分だけ上へずらして項目とサブメニュー先頭項目の高さを揃える。
		// 親メニューと同じモーダルセッションに加わる(親の項目もホバー/クリックできる)。
		_subMenuPopup = Open(*root, std::move(subMenu), item, UiPopupPlacement::Right, nullptr, /*joinParentModal*/ true);
		_subMenuItem = &item;
		item.InvalidatePaint();
	}

	void UiMenu::CloseSubMenu()
	{
		if (_subMenuPopup != kUiPopupNone && GetRoot() != nullptr)
		{
			GetRoot()->ClosePopup(_subMenuPopup);
		}
		_subMenuPopup = kUiPopupNone;
		if (_subMenuItem != nullptr)
		{
			_subMenuItem->InvalidatePaint();
			_subMenuItem = nullptr;
		}
	}

	bool UiMenu::OnKeyEvent(const UiKeyEvent& event)
	{
		if (!event.pressed)
		{
			return false;
		}
		switch (event.key)
		{
		case Key::RightArrow:
		{
			// フォーカス中の項目にサブメニューがあれば開く(無ければ消費してナビへ回さない=横移動しない)。
			UiWidget* const focused{ GetRoot() != nullptr ? GetRoot()->GetInputDispatcher().GetFocusManager().GetFocused() : nullptr };
			if (UiMenuItem* const item{ Cast<UiMenuItem>(focused) })
			{
				if (item->HasSubMenu() && item->GetParent() == this)
				{
					OpenSubMenu(*item);
				}
			}
			return true;
		}
		case Key::LeftArrow:
			if (IsSubMenu() && GetRoot() != nullptr)
			{
				GetRoot()->ClosePopup(GetRoot()->FindPopupOf(*this));	// 親項目へフォーカスが戻る
			}
			return true;
		default:
			return false;
		}
	}

	void UiMenu::OnUnmounted()
	{
		// 自分が閉じられたらサブメニューも道連れ。
		if (_subMenuPopup != kUiPopupNone && GetRoot() != nullptr)
		{
			GetRoot()->ClosePopup(_subMenuPopup);
		}
		_subMenuPopup = kUiPopupNone;
		_subMenuItem = nullptr;
	}

	//--- UiMenuBar

	UiMenuBar::UiMenuBar()
	{
		SetDirection(UiStackDirection::Horizontal);
		SetSpacing(0.0f);
		SetVisibility(UiVisibility::Visible);	// バーの空き領域は自分が受ける
	}

	void UiMenuBar::AddMenu(const StringView title, UiMenuFactory&& factory)
	{
		std::unique_ptr<UiMenuBarItem> item{ std::make_unique<UiMenuBarItem>() };
		item->SetTitle(title);
		item->SetIndex(GetChildren().size());
		item->SetFactory(std::move(factory));
		item->SetStyle(_style);
		AddChild(std::move(item));
	}

	void UiMenuBar::SetStyle(const UiMenuStyle& style)
	{
		_style = style;
		for (const std::unique_ptr<UiWidget>& child : GetChildren())
		{
			if (UiMenuBarItem* const item{ Cast<UiMenuBarItem>(child.get()) })
			{
				item->SetStyle(style);
			}
		}
		InvalidateLayout();
	}

	bool UiMenuBar::IsMenuOpen() const noexcept
	{
		return _openPopup != kUiPopupNone && GetRoot() != nullptr && GetRoot()->IsPopupOpen(_openPopup);
	}

	void UiMenuBar::OpenAt(const std::size_t index)
	{
		UiRoot* const root{ GetRoot() };
		if (root == nullptr || index >= GetChildren().size())
		{
			return;
		}
		if (IsMenuOpen() && _openIndex == index)
		{
			return;
		}
		CloseOpenMenu();
		UiMenuBarItem* const item{ Cast<UiMenuBarItem>(GetChildren()[index].get()) };
		if (item == nullptr)
		{
			return;
		}
		std::unique_ptr<UiMenu> menu{ item->CreateMenu() };
		if (menu == nullptr)
		{
			return;
		}
		// バー自身はモーダル中もヒットを許す(隣のタイトルへのホバー/クリックで切り替える)。
		_openPopup = UiMenu::Open(*root, std::move(menu), *item, UiPopupPlacement::Below, this);
		_openIndex = index;
		InvalidatePaint();
	}

	void UiMenuBar::CloseOpenMenu()
	{
		if (IsMenuOpen())
		{
			UiMenu::CloseChain(*GetRoot());
		}
		_openPopup = kUiPopupNone;
		_openIndex = npos;
		InvalidatePaint();
	}

	void UiMenuBar::PaintContent(UiPaintContext& context)
	{
		context.DrawList().AddRect(GetArrangedRect(), context.ApplyOpacity(_background.ToRgba8()));
	}

	//--- UiMenuBarItem

	UiMenuBarItem::UiMenuBarItem()
	{
		SetVisibility(UiVisibility::Visible);
		SetSemanticRole(UiSemanticRole::Button);
	}

	void UiMenuBarItem::SetTitle(const StringView title)
	{
		_title.Set(title);
		InvalidateLayout();
	}

	std::unique_ptr<UiMenu> UiMenuBarItem::CreateMenu() const
	{
		return _factory.IsBound() ? _factory.Execute() : nullptr;
	}

	void UiMenuBarItem::SetStyle(const UiMenuStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	UiMenuBar* UiMenuBarItem::OwnerBar() const noexcept
	{
		return Cast<UiMenuBar>(GetParent());
	}

	void UiMenuBarItem::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
		// メニューが開いている間は、隣のタイトルへ乗るだけで切り替わる。
		if (UiMenuBar* const bar{ OwnerBar() })
		{
			if (bar->IsMenuOpen() && bar->GetOpenIndex() != _index)
			{
				bar->OpenAt(_index);
			}
		}
	}

	void UiMenuBarItem::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	bool UiMenuBarItem::OnPointerEvent(const UiPointerEvent& event)
	{
		UiMenuBar* const bar{ OwnerBar() };
		if (bar == nullptr)
		{
			return false;
		}
		switch (event.type)
		{
		case UiPointerEventType::Move:
			// メニューが開いている間は、隣のタイトルへ乗るだけで切り替わる。
			// (メニューはモーダルなのでここには届かない → UiMenuBar 側の同期判定は UiRoot の hover では
			//  なくポインタ位置で行う必要があるが、モーダル中はバー自身が当たらないため、切替は
			//  Down で行う。ホバー切替はモーダル外ヒットを許す将来の拡張点。)
			return false;
		case UiPointerEventType::Down:
			if (event.button == MouseButton::Left)
			{
				if (bar->GetOpenIndex() == _index)
				{
					bar->CloseOpenMenu();
				}
				else
				{
					bar->OpenAt(_index);
				}
				return true;
			}
			return false;
		default:
			return false;
		}
	}

	Vector2f UiMenuBarItem::MeasureContent(const UiConstraints& /*constraints*/)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		const Vector2f title{ _title.Measure(provider, MenuFont(_style), kUiUnbounded) };
		return Vector2f{ title.GetX() + 24.0f, _style.itemHeight + 2.0f };
	}

	void UiMenuBarItem::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const UiMenuBar* const bar{ OwnerBar() };
		const bool open{ bar != nullptr && bar->GetOpenIndex() == _index };
		if (open || _hovered)
		{
			context.DrawList().AddRoundedRect(rect.Deflate(UiMargin{ 2.0f, 2.0f, 2.0f, 2.0f }), _style.cornerRadius,
				context.ApplyOpacity(_style.itemHighlight.ToRgba8()));
		}
		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider == nullptr)
		{
			return;
		}
		_title.Ensure(*provider, MenuFont(_style), kUiUnbounded);
		const float textHeight{ _title.shaped.size.GetY() > 0.0f ? _title.shaped.size.GetY() : _style.fontSize };
		_title.Paint(context, Vector2f{ rect.Left() + 12.0f, rect.Top() + (rect.Height() - textHeight) * 0.5f },
			context.ApplyOpacity(_style.text.ToRgba8()));
	}
}
