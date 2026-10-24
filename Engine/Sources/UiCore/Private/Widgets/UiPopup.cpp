#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiPopup.h>

namespace zen::ui
{
	//--- UiPopupHost

	UiPopupHost::UiPopupHost()
	{
		// 自分は当たらない(空き領域のクリックを飲まない)。ポップアップ本体だけがヒット対象。
		SetVisibility(UiVisibility::SelfHitTestInvisible);
	}

	UiPopupHost::~UiPopupHost()
	{
		// 子より先にスコープ(effect)を殺す。
		for (const std::unique_ptr<Entry>& entry : _entries)
		{
			entry->scope.Reset();
		}
	}

	UiPopupId UiPopupHost::Open(std::unique_ptr<UiWidget> content, const UiPopupOptions& options)
	{
		ZEN_ASSERT(content != nullptr);
		ZEN_ASSERT(IsMounted());
		std::unique_ptr<Entry> entry{ std::make_unique<Entry>() };
		entry->id = _nextId++;
		entry->options = options;
		UiWidget& widget{ *content };
		SetParent(widget, this);
		if (!options.hitTestable)
		{
			widget.SetVisibility(UiVisibility::HitTestInvisible);
		}
		Entry& entryRef{ *entry };
		_children.Add(std::move(content));
		_entries.Add(std::move(entry));
		widget.Mount(*GetRoot(), entryRef.scope);
		if (options.modal)
		{
			UiInputDispatcher& dispatcher{ GetRoot()->GetInputDispatcher() };
			if (options.joinTopModal && dispatcher.GetTopModal() != nullptr)
			{
				dispatcher.AddModalRoot(widget);
			}
			else
			{
				dispatcher.PushModal(widget, options.lightDismiss, UiWidget::Resolve(options.hitPassThrough));
			}
		}
		InvalidateLayout();
		return entryRef.id;
	}

	void UiPopupHost::Close(const UiPopupId id)
	{
		for (std::size_t i{ 0 }; i < _entries.Num(); ++i)
		{
			Entry& entry{ *_entries[i] };
			if (entry.id != id || entry.closing)
			{
				continue;
			}
			entry.closing = true;
			UiWidget& widget{ *_children[i] };
			if (entry.options.modal && GetRoot() != nullptr)
			{
				GetRoot()->GetInputDispatcher().PopModal(widget);	// フォーカスを開く前へ戻す
			}
			widget.SetVisibility(UiVisibility::Collapsed);	// 即座に非表示・非ヒット(破棄は FlushClosed)
			InvalidateLayout();
			return;
		}
	}

	void UiPopupHost::CloseGroup(const uint32_t group)
	{
		// 手前(後に開いたもの)から閉じる=モーダルスタックの復元順と一致する。
		for (std::size_t i{ _entries.Num() }; i-- > 0;)
		{
			if (_entries[i]->options.group == group)
			{
				Close(_entries[i]->id);
			}
		}
	}

	void UiPopupHost::CloseAll()
	{
		for (std::size_t i{ _entries.Num() }; i-- > 0;)
		{
			Close(_entries[i]->id);
		}
	}

	bool UiPopupHost::IsOpen(const UiPopupId id) const noexcept
	{
		for (const std::unique_ptr<Entry>& entry : _entries)
		{
			if (entry->id == id)
			{
				return !entry->closing;
			}
		}
		return false;
	}

	UiWidget* UiPopupHost::GetContent(const UiPopupId id) const noexcept
	{
		for (std::size_t i{ 0 }; i < _entries.Num(); ++i)
		{
			if (_entries[i]->id == id && !_entries[i]->closing)
			{
				return _children[i].get();
			}
		}
		return nullptr;
	}

	UiPopupId UiPopupHost::FindPopupOf(const UiWidget& widget) const noexcept
	{
		// widget から親を辿り、自分の直下の子に当たったらそのエントリ。
		const UiWidget* top{ &widget };
		while (top != nullptr && top->GetParent() != this)
		{
			top = top->GetParent();
		}
		if (top == nullptr)
		{
			return kUiPopupNone;
		}
		for (std::size_t i{ 0 }; i < _children.Num(); ++i)
		{
			if (_children[i].get() == top)
			{
				return _entries[i]->closing ? kUiPopupNone : _entries[i]->id;
			}
		}
		return kUiPopupNone;
	}

	std::size_t UiPopupHost::GetOpenCount() const noexcept
	{
		std::size_t count{ 0 };
		for (const std::unique_ptr<Entry>& entry : _entries)
		{
			count += entry->closing ? 0 : 1;
		}
		return count;
	}

	void UiPopupHost::FlushClosed()
	{
		for (std::size_t i{ _entries.Num() }; i-- > 0;)
		{
			if (!_entries[i]->closing)
			{
				continue;
			}
			// effect → unmount → 破棄の順(死んだウィジェットを effect が触らない)。
			_entries[i]->scope.Reset();
			_children[i]->Unmount();
			_children.RemoveAt(i);
			_entries.RemoveAt(i);
		}
	}

	Vector2f UiPopupHost::MeasureContent(const UiConstraints& constraints)
	{
		// 常にビューポート全面(配置は ArrangeContent が options から決める)。
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			(void)child->Measure(UiConstraints::Loose(constraints.max));
		}
		return constraints.max;
	}

	UiRect UiPopupHost::Place(const UiPopupOptions& options, const Vector2f size, const UiRect& viewport) noexcept
	{
		const UiRect& anchor{ options.anchor };
		Vector2f position{ anchor.position };
		switch (options.placement)
		{
		case UiPopupPlacement::Below:
			position = Vector2f{ anchor.Left(), anchor.Bottom() };
			if (position.GetY() + size.GetY() > viewport.Bottom() && anchor.Top() - size.GetY() >= viewport.Top())
			{
				position.SetY(anchor.Top() - size.GetY());	// 下に入らない → 上へ反転
			}
			break;
		case UiPopupPlacement::Above:
			position = Vector2f{ anchor.Left(), anchor.Top() - size.GetY() };
			if (position.GetY() < viewport.Top() && anchor.Bottom() + size.GetY() <= viewport.Bottom())
			{
				position.SetY(anchor.Bottom());
			}
			break;
		case UiPopupPlacement::Right:
			position = Vector2f{ anchor.Right(), anchor.Top() };
			if (position.GetX() + size.GetX() > viewport.Right() && anchor.Left() - size.GetX() >= viewport.Left())
			{
				position.SetX(anchor.Left() - size.GetX());
			}
			break;
		case UiPopupPlacement::Left:
			position = Vector2f{ anchor.Left() - size.GetX(), anchor.Top() };
			if (position.GetX() < viewport.Left() && anchor.Right() + size.GetX() <= viewport.Right())
			{
				position.SetX(anchor.Right());
			}
			break;
		case UiPopupPlacement::AtPoint:
			break;
		case UiPopupPlacement::Center:
			position = Vector2f{ viewport.Left() + (viewport.Width() - size.GetX()) * 0.5f,
				viewport.Top() + (viewport.Height() - size.GetY()) * 0.5f };
			break;
		}
		position += options.offset;
		// 最後にビューポートへ収める(左上優先)。
		if (position.GetX() + size.GetX() > viewport.Right())
		{
			position.SetX(viewport.Right() - size.GetX());
		}
		if (position.GetY() + size.GetY() > viewport.Bottom())
		{
			position.SetY(viewport.Bottom() - size.GetY());
		}
		if (position.GetX() < viewport.Left())
		{
			position.SetX(viewport.Left());
		}
		if (position.GetY() < viewport.Top())
		{
			position.SetY(viewport.Top());
		}
		return UiRect{ position, size };
	}

	void UiPopupHost::ArrangeContent(const UiRect& finalRect)
	{
		for (std::size_t i{ 0 }; i < _children.Num(); ++i)
		{
			UiWidget& child{ *_children[i] };
			if (child.GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			UiPopupOptions options{ _entries[i]->options };
			if (const UiWidget* const anchor{ UiWidget::Resolve(options.anchorWidget) })
			{
				if (anchor->IsMounted())
				{
					options.anchor = anchor->GetArrangedRect();
				}
			}
			child.Arrange(Place(options, child.GetDesiredSize(), finalRect));
		}
	}

	void UiPopupHost::PaintBody(UiPaintContext& context)
	{
		// 各ポップアップの直前に backdrop(全面塗り)を挟む=後に開いたダイアログほど手前で暗くなる。
		for (std::size_t i{ 0 }; i < _children.Num(); ++i)
		{
			const Entry& entry{ *_entries[i] };
			if (entry.closing || _children[i]->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			if (entry.options.backdrop.GetA() > 0.0f)
			{
				context.DrawList().AddRect(GetArrangedRect(), context.ApplyOpacity(ToVertexColor(entry.options.backdrop)));
			}
			_children[i]->Paint(context);
		}
	}

	void UiPopupHost::MountChildren(UiRoot& /*root*/, UiMountScope& /*scope*/)
	{
		// 各ポップアップは Open 時に自前スコープでマウント済み(既定の再帰は使わない)。
	}

	void UiPopupHost::UnmountChildren()
	{
		for (std::size_t i{ 0 }; i < _children.Num(); ++i)
		{
			_entries[i]->scope.Reset();
			_children[i]->Unmount();
		}
	}

	//--- UiPopup

	UiPopup::UiPopup()
	{
		SetVisibility(UiVisibility::Visible);	// 枠の空き領域も自分が受ける(下へ抜けない)
	}

	void UiPopup::SetStyle(const UiPopupStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	void UiPopup::OnLightDismiss(const UiDismissReason reason)
	{
		UiRoot* const root{ GetRoot() };
		if (root == nullptr)
		{
			return;
		}
		const UiPopupId self{ root->FindPopupOf(*this) };
		if (_dismissClosesGroup && reason == UiDismissReason::OutsideClick)
		{
			if (UiWidget* const content{ root->GetPopupContent(self) })
			{
				(void)content;
			}
			root->ClosePopupGroup(kUiPopupGroupMenu);
		}
		root->ClosePopup(self);
	}

	Vector2f UiPopup::MeasureContent(const UiConstraints& constraints)
	{
		const UiMargin& padding{ _style.padding };
		const Vector2f available{
			constraints.HasBoundedWidth() ? constraints.max.GetX() - padding.Horizontal() : kUiUnbounded,
			constraints.HasBoundedHeight() ? constraints.max.GetY() - padding.Vertical() : kUiUnbounded };
		const Vector2f inner{ UiOverlay::MeasureContent(UiConstraints::Loose(available)) };
		return Vector2f{ inner.GetX() + padding.Horizontal(), inner.GetY() + padding.Vertical() };
	}

	void UiPopup::ArrangeContent(const UiRect& finalRect)
	{
		UiOverlay::ArrangeContent(finalRect.Deflate(_style.padding));
	}

	void UiPopup::PaintContent(UiPaintContext& context)
	{
		UiBoxEffects effects{};
		effects.borderThickness = _style.borderThickness;
		effects.borderColor = context.ApplyOpacity(ToVertexColor(_style.border));
		if (_style.shadow.size > 0.0f)
		{
			effects.shadowSize = _style.shadow.size;
			effects.shadowOffset = _style.shadow.offset;
			effects.shadowColor = context.ApplyOpacity(ToVertexColor(_style.shadow.color));
		}
		context.DrawList().AddRoundedBox(
			GetArrangedRect(), UiCornerRadii{ _style.cornerRadius }, context.ApplyOpacity(ToVertexColor(_style.background)), effects);
	}

	//--- ダイアログ

	namespace
	{
		/** ダイアログ枠(Escape/外側クリックで callback(cancel) を出してから閉じる)。 */
		class UiDialogFrame final : public UiPopup
		{
		public:
			TDelegate<void(std::size_t)> onClosed{};

			void Finish(const std::size_t result)
			{
				if (_finished)
				{
					return;
				}
				_finished = true;
				if (UiRoot* const root{ GetRoot() })
				{
					root->ClosePopup(root->FindPopupOf(*this));
				}
				onClosed.ExecuteIfBound(result);
			}

			void OnLightDismiss(const UiDismissReason reason) override
			{
				if (reason == UiDismissReason::Escape)
				{
					Finish(kUiDialogCancelled);
				}
				// 外側クリックでは閉じない(ダイアログ)。
			}

		private:
			bool _finished{ false };
		};
	}

	UiPopupId UiOpenModal(UiRoot& root, std::unique_ptr<UiWidget> content, const bool backdrop, UiMountScope* const owner)
	{
		std::unique_ptr<UiPopup> frame{ std::make_unique<UiPopup>() };
		UiPopupStyle style{};
		style.padding = UiMargin{ 16.0f };
		frame->SetStyle(style);
		frame->AddChild(std::move(content));
		UiPopupOptions options{};
		options.placement = UiPopupPlacement::Center;
		options.group = kUiPopupGroupDialog;
		options.modal = true;
		options.lightDismiss = true;	// Escape のため(外側クリックは UiPopup 既定=閉じる… ダイアログは UiOpenDialog を推奨)
		if (backdrop)
		{
			options.backdrop = LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.45f);
		}
		const UiPopupId id{ root.OpenPopup(std::move(frame), options) };
		if (owner != nullptr)
		{
			owner->Lifetime().OwnPopup(root, id);
		}
		return id;
	}

	UiPopupId UiOpenDialog(UiRoot& root, const UiDialogDesc& desc, TDelegate<void(std::size_t)>&& callback, UiMountScope* const owner)
	{
		std::unique_ptr<UiDialogFrame> frame{ std::make_unique<UiDialogFrame>() };
		if (owner != nullptr)
		{
			// 所有者の寿命で守る: 所有者が先に破棄されたらコールバックは no-op。
			frame->onClosed = TDelegate<void(std::size_t)>::CreateLambda(
				UiGuard(owner->GetToken(), [callback = std::move(callback)](const std::size_t index) { callback.ExecuteIfBound(index); }));
		}
		else
		{
			frame->onClosed = std::move(callback);
		}
		UiPopupStyle style{};
		style.padding = UiMargin{ 20.0f, 16.0f, 20.0f, 16.0f };
		frame->SetStyle(style);
		UiDialogFrame* const framePtr{ frame.get() };

		std::unique_ptr<UiStackPanel> column{ std::make_unique<UiStackPanel>() };
		column->SetDirection(UiStackDirection::Vertical);
		column->SetSpacing(12.0f);
		column->SetPreferredSize(Vector2f{ desc.width, 0.0f });
		if (!desc.title.IsEmpty())
		{
			std::unique_ptr<UiTextBlock> title{ std::make_unique<UiTextBlock>() };
			title->SetText(desc.title);
			title->SetFontSize(18.0f);
			title->SetColor(LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f));
			column->AddChild(std::move(title));
		}
		if (!desc.message.IsEmpty())
		{
			std::unique_ptr<UiTextBlock> message{ std::make_unique<UiTextBlock>() };
			message->SetText(desc.message);
			message->SetFontSize(15.0f);
			message->SetCrossAlignment(UiAlignment::Stretch);
			column->AddChild(std::move(message));
		}
		std::unique_ptr<UiStackPanel> buttons{ std::make_unique<UiStackPanel>() };
		buttons->SetDirection(UiStackDirection::Horizontal);
		buttons->SetSpacing(8.0f);
		buttons->SetCrossAlignment(UiAlignment::End);
		const std::size_t count{ desc.buttons.empty() ? 1 : desc.buttons.size() };
		const StringView fallback{ u8"OK" };
		UiButton* defaultButton{ nullptr };
		for (std::size_t i{ 0 }; i < count; ++i)
		{
			std::unique_ptr<UiButton> button{ std::make_unique<UiButton>() };
			button->SetPreferredSize(Vector2f{ 96.0f, 30.0f });
			button->SetCornerRadius(5.0f);
			button->SetOnClick(TDelegate<void()>::CreateLambda([framePtr, i] { framePtr->Finish(i); }));
			std::unique_ptr<UiTextBlock> label{ std::make_unique<UiTextBlock>() };
			label->SetText(desc.buttons.empty() ? fallback : desc.buttons[i]);
			label->SetFontSize(15.0f);
			button->SetContent(std::move(label));	// 中身の揃えは既定の中央
			if (i == desc.defaultButton)
			{
				defaultButton = button.get();
			}
			buttons->AddChild(std::move(button));
		}
		column->AddChild(std::move(buttons));
		frame->AddChild(std::move(column));

		UiPopupOptions options{};
		options.placement = UiPopupPlacement::Center;
		options.group = kUiPopupGroupDialog;
		options.modal = true;
		options.lightDismiss = true;
		if (desc.backdrop)
		{
			options.backdrop = LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.45f);
		}
		const UiPopupId id{ root.OpenPopup(std::move(frame), options) };
		if (owner != nullptr)
		{
			owner->Lifetime().OwnPopup(root, id);
		}
		if (defaultButton != nullptr)
		{
			root.GetInputDispatcher().GetFocusManager().SetFocus(defaultButton);
		}
		return id;
	}

	//--- UiToolTip

	UiToolTip::UiToolTip()
	{
		SetVisibility(UiVisibility::HitTestInvisible);
	}

	void UiToolTip::SetText(const StringView text)
	{
		if (_text.Equals(text))
		{
			return;
		}
		_text = text;
		_shapeDirty = true;
		InvalidateLayout();
	}

	void UiToolTip::SetStyle(const UiToolTipStyle& style)
	{
		_style = style;
		_shapeDirty = true;
		InvalidateLayout();
	}

	Vector2f UiToolTip::MeasureContent(const UiConstraints& /*constraints*/)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		UiFontDesc font{};
		font.size = _style.fontSize;
		const float wrap{ _style.maxWidth - _style.padding.Horizontal() };
		const Vector2f text{ provider != nullptr ? provider->MeasureText(_text.ToView(), font, wrap) : Vector2f{ 0.0f, _style.fontSize } };
		return Vector2f{ text.GetX() + _style.padding.Horizontal(), text.GetY() + _style.padding.Vertical() };
	}

	void UiToolTip::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		UiBoxEffects effects{};
		effects.borderThickness = 1.0f;
		effects.borderColor = context.ApplyOpacity(ToVertexColor(_style.border));
		context.DrawList().AddRoundedBox(
			rect, UiCornerRadii{ _style.cornerRadius }, context.ApplyOpacity(ToVertexColor(_style.background)), effects);

		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider == nullptr || _text.IsEmpty())
		{
			return;
		}
		UiFontDesc font{};
		font.size = _style.fontSize;
		const float wrap{ _style.maxWidth - _style.padding.Horizontal() };
		if (_shapeDirty || provider->GetGlyphCacheVersion() != _shapedFontVersion)
		{
			for (int attempt{ 0 }; attempt < 3; ++attempt)
			{
				const uint32_t before{ provider->GetGlyphCacheVersion() };
				provider->Shape(_text.ToView(), font, wrap, _shaped);
				_shapedFontVersion = provider->GetGlyphCacheVersion();
				if (_shapedFontVersion == before)
				{
					break;
				}
			}
			_shapeDirty = false;
		}
		const Vector2f origin{ rect.Left() + _style.padding.left, rect.Top() + _style.padding.top };
		const uint32_t color{ context.ApplyOpacity(ToVertexColor(_style.text)) };
		for (const UiTextRun& run : _shaped.runs)
		{
			context.DrawList().AddGlyphRun(
				Span<const UiGlyphQuad>{ run.glyphs.GetData(), run.glyphs.Num() }, origin, color, run.atlasTexture);
		}
	}
}
