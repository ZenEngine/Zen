#include <ZnUiCore/Input/UiClipboard.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Text/UiTextGeometry.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiTextBox.h>

#include <cmath>

namespace zen::ui
{
	namespace
	{
		constexpr float kBlinkPeriod{ 1.0f };			// 点滅周期(秒)。前半が表示
		constexpr float kMultiClickSeconds{ 0.4f };
		constexpr float kMultiClickDistance{ 4.0f };
		constexpr float kDefaultWidth{ 200.0f };
		constexpr float kMultiLineRows{ 4.0f };

		[[nodiscard]] float Clamp(const float value, const float low, const float high) noexcept
		{
			return value < low ? low : (value > high ? high : value);
		}
	}

	UiTextBox::UiTextBox()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::Text);
	}

	void UiTextBox::OnPropertiesChanged()
	{
		_buffer.SetMultiLine(_multiLine);
		_shapeDirty = true;
		UiWidget::OnPropertiesChanged();
	}

	void UiTextBox::SetText(const StringView text)
	{
		if (_buffer.HasComposition() || _buffer.GetText().Equals(text))
		{
			return;
		}
		_buffer.SetText(text);
		_notifiedRevision = _buffer.GetRevision();	// モデル起点=通知しない
		_shapeDirty = true;
		_scroll = Vector2f{};
		InvalidateLayout();
	}

	void UiTextBox::SetPlaceholder(const StringView text)
	{
		if (_placeholder.Equals(text))
		{
			return;
		}
		_placeholder = text;
		_shapeDirty = true;
		InvalidatePaint();
	}

	void UiTextBox::SetFontSize(const float size)
	{
		if (_style.fontSize == size)
		{
			return;
		}
		_style.fontSize = size;
		_shapeDirty = true;
		_cachedLineHeight = 0.0f;
		InvalidateLayout();
	}

	void UiTextBox::SetMultiLine(const bool multiLine)
	{
		if (_multiLine == multiLine)
		{
			return;
		}
		_multiLine = multiLine;
		_buffer.SetMultiLine(multiLine);
		_shapeDirty = true;
		InvalidateLayout();
	}

	void UiTextBox::SetReadOnly(const bool readOnly)
	{
		_readOnly = readOnly;
		InvalidatePaint();
	}

	void UiTextBox::SetStyle(const UiTextBoxStyle& style)
	{
		_style = style;
		_shapeDirty = true;
		_cachedLineHeight = 0.0f;
		InvalidateLayout();
	}

	void UiTextBox::SelectAll()
	{
		_buffer.SelectAll();
		InvalidatePaint();
	}

	//--- 幾何

	UiRect UiTextBox::InnerRect() const noexcept
	{
		return GetArrangedRect().Deflate(_style.padding);
	}

	Vector2f UiTextBox::TextOrigin() const noexcept
	{
		return InnerRect().position - _scroll;
	}

	float UiTextBox::LineHeight() const noexcept
	{
		return _cachedLineHeight > 0.0f ? _cachedLineHeight : _style.fontSize * 1.25f;
	}

	UiRect UiTextBox::GetCaretRect() const noexcept
	{
		const std::size_t length{ _shapedIsPlaceholder ? 0 : _shapedText.Len() };
		const UiRect local{ _shapedIsPlaceholder
			? UiRect{ 0.0f, 0.0f, 1.0f, LineHeight() }
			: UiTextCaretRect(_shaped, static_cast<uint32_t>(length), static_cast<uint32_t>(_buffer.GetDisplayCaret()), LineHeight()) };
		return local.Offset(TextOrigin());
	}

	uint32_t UiTextBox::HitTest(const Vector2f position) const noexcept
	{
		if (_shapedIsPlaceholder)
		{
			return 0;
		}
		return UiTextHitTest(_shaped, static_cast<uint32_t>(_shapedText.Len()), position - TextOrigin());
	}

	void UiTextBox::EnsureShaped(IUiFontProvider& provider)
	{
		UiFontDesc font{};
		font.size = _style.fontSize;
		if (_cachedLineHeight <= 0.0f)
		{
			_cachedLineHeight = provider.MeasureText(u8"Ag", font, kUiUnbounded).GetY();
		}
		const float wrapWidth{ _multiLine ? InnerRect().Width() : kUiUnbounded };
		String display{ _buffer.GetDisplayText() };
		const bool placeholder{ display.IsEmpty() && !_placeholder.IsEmpty() };
		if (placeholder)
		{
			display = _placeholder;
		}
		const bool textChanged{ !_shapedText.Equals(display.ToView()) || placeholder != _shapedIsPlaceholder };
		if (!_shapeDirty && !textChanged && wrapWidth == _shapedWrapWidth
			&& provider.GetGlyphCacheVersion() == _shapedFontVersion)
		{
			return;
		}
		for (int attempt{ 0 }; attempt < 3; ++attempt)
		{
			const uint32_t before{ provider.GetGlyphCacheVersion() };
			provider.Shape(display.ToView(), font, wrapWidth, _shaped);
			_shapedFontVersion = provider.GetGlyphCacheVersion();
			if (_shapedFontVersion == before)
			{
				break;
			}
		}
		_shapedText = std::move(display);
		_shapedIsPlaceholder = placeholder;
		_shapedWrapWidth = wrapWidth;
		_shapeDirty = false;
	}

	void UiTextBox::ScrollCaretIntoView()
	{
		const UiRect inner{ InnerRect() };
		if (inner.IsEmpty())
		{
			return;
		}
		// キャレット(テキスト原点相対)を内側矩形に収める。
		const UiRect caret{ GetCaretRect().Offset(Vector2f{} - TextOrigin()) };
		const float contentWidth{ _shaped.size.GetX() };
		const float contentHeight{ _shaped.size.GetY() > 0.0f ? _shaped.size.GetY() : LineHeight() };
		Vector2f scroll{ _scroll };
		if (!_multiLine)
		{
			if (caret.Right() > scroll.GetX() + inner.Width())
			{
				scroll.SetX(caret.Right() - inner.Width());
			}
			if (caret.Left() < scroll.GetX())
			{
				scroll.SetX(caret.Left());
			}
			const float maxX{ contentWidth + 1.0f - inner.Width() };
			scroll.SetX(Clamp(scroll.GetX(), 0.0f, maxX > 0.0f ? maxX : 0.0f));
			scroll.SetY(0.0f);
		}
		else
		{
			if (caret.Bottom() > scroll.GetY() + inner.Height())
			{
				scroll.SetY(caret.Bottom() - inner.Height());
			}
			if (caret.Top() < scroll.GetY())
			{
				scroll.SetY(caret.Top());
			}
			const float maxY{ contentHeight - inner.Height() };
			scroll.SetY(Clamp(scroll.GetY(), 0.0f, maxY > 0.0f ? maxY : 0.0f));
			scroll.SetX(0.0f);
		}
		if (scroll != _scroll)
		{
			_scroll = scroll;
			InvalidatePaint();
		}
	}

	void UiTextBox::ResetBlink()
	{
		_blinkSeconds = 0.0f;
		_caretVisible = true;
	}

	void UiTextBox::NotifyIfChanged()
	{
		if (_buffer.GetRevision() != _notifiedRevision)
		{
			_notifiedRevision = _buffer.GetRevision();
			_onTextChanged.ExecuteIfBound(_buffer.GetText());
		}
	}

	void UiTextBox::AfterEdit()
	{
		ResetBlink();
		if (_multiLine)
		{
			InvalidateLayout();	// 行数が変わりうる
		}
		else
		{
			InvalidatePaint();
		}
		NotifyIfChanged();
	}

	//--- クリップボード

	void UiTextBox::Copy()
	{
		IUiClipboard* const clipboard{ GetRoot() != nullptr ? GetRoot()->GetClipboard() : nullptr };
		if (clipboard != nullptr && _buffer.HasSelection())
		{
			clipboard->SetText(_buffer.GetSelectedText());
		}
	}

	void UiTextBox::Cut()
	{
		if (_readOnly)
		{
			Copy();
			return;
		}
		Copy();
		_buffer.DeleteSelection();
		AfterEdit();
	}

	void UiTextBox::Paste()
	{
		IUiClipboard* const clipboard{ GetRoot() != nullptr ? GetRoot()->GetClipboard() : nullptr };
		if (_readOnly || clipboard == nullptr)
		{
			return;
		}
		String text;
		if (clipboard->GetText(text) && !text.IsEmpty())
		{
			_buffer.BreakUndoGroup();
			_buffer.Insert(text.ToView());
			_buffer.BreakUndoGroup();
			AfterEdit();
		}
	}

	//--- 入力

	bool UiTextBox::OnKeyEvent(const UiKeyEvent& event)
	{
		if (!event.pressed)
		{
			return false;
		}
		const bool select{ event.Shift() };
		const bool word{ event.Ctrl() };
		if (_buffer.HasComposition())
		{
			// IME 未確定中のキーは IME のもの(OS 側で処理済み)。ここでは食うだけ。
			return true;
		}
		switch (event.key)
		{
		case Key::LeftArrow:
			word ? _buffer.MoveWordLeft(select) : _buffer.MoveLeft(select);
			break;
		case Key::RightArrow:
			word ? _buffer.MoveWordRight(select) : _buffer.MoveRight(select);
			break;
		case Key::UpArrow:
		case Key::DownArrow:
		{
			if (!_multiLine)
			{
				return false;	// 単一行の上下はフォーカスナビへ
			}
			const UiRect caret{ GetCaretRect().Offset(Vector2f{} - TextOrigin()) };
			const float y{ event.key == Key::UpArrow ? caret.Top() - LineHeight() * 0.5f : caret.Bottom() + LineHeight() * 0.5f };
			if (y < 0.0f)
			{
				_buffer.MoveDocumentStart(select);
			}
			else if (y > _shaped.size.GetY())
			{
				_buffer.MoveDocumentEnd(select);
			}
			else
			{
				_buffer.MoveTo(UiTextHitTest(_shaped, static_cast<uint32_t>(_shapedText.Len()), Vector2f{ caret.Left(), y }), select);
			}
			break;
		}
		case Key::Home:
			word ? _buffer.MoveDocumentStart(select) : _buffer.MoveLineStart(select);
			break;
		case Key::End:
			word ? _buffer.MoveDocumentEnd(select) : _buffer.MoveLineEnd(select);
			break;
		case Key::Backspace:
			if (_readOnly)
			{
				return true;
			}
			word ? _buffer.DeleteWordBackward() : _buffer.DeleteBackward();
			break;
		case Key::Delete:
			if (_readOnly)
			{
				return true;
			}
			if (select)
			{
				Cut();	// Shift+Delete = 切り取り
				return true;
			}
			word ? _buffer.DeleteWordForward() : _buffer.DeleteForward();
			break;
		case Key::Insert:
			if (event.Ctrl())
			{
				Copy();
			}
			else if (select)
			{
				Paste();
			}
			return true;
		case Key::Enter:
		case Key::KeypadEnter:
			if (_multiLine && !event.Ctrl() && !_readOnly)
			{
				_buffer.InsertNewLine();
				break;
			}
			_buffer.BreakUndoGroup();
			_onSubmit.ExecuteIfBound(_buffer.GetText());
			return true;
		case Key::A:
			if (!event.Ctrl())
			{
				return true;	// 文字キーは OnTextInput 側で入る(ここでは消費だけ)
			}
			_buffer.SelectAll();
			break;
		case Key::C:
			if (!event.Ctrl())
			{
				return true;
			}
			Copy();
			return true;
		case Key::X:
			if (!event.Ctrl())
			{
				return true;
			}
			Cut();
			return true;
		case Key::V:
			if (!event.Ctrl())
			{
				return true;
			}
			Paste();
			return true;
		case Key::Z:
			if (!event.Ctrl())
			{
				return true;
			}
			if (_readOnly)
			{
				return true;
			}
			select ? _buffer.Redo() : _buffer.Undo();
			AfterEdit();
			return true;
		case Key::Y:
			if (!event.Ctrl())
			{
				return true;
			}
			if (!_readOnly)
			{
				_buffer.Redo();
				AfterEdit();
			}
			return true;
		case Key::Tab:
		case Key::Escape:
			return false;	// ナビ / モーダルへ
		default:
			// 扱わないキー(Ctrl+S / F5 / 修飾キー単体など)はコマンド層・ナビへ流す。
			// ゲームへ漏れない保証は同期段(WantsTextInput で全キー消費)が担う。
			return false;
		}
		ResetBlink();
		ScrollCaretIntoView();
		AfterEdit();
		return true;
	}

	bool UiTextBox::OnTextInput(const UiTextInputEvent& event)
	{
		if (_readOnly || event.codePoint < 0x20 || event.codePoint == 0x7F)
		{
			return true;
		}
		_buffer.InsertCodePoint(event.codePoint);
		AfterEdit();
		return true;
	}

	bool UiTextBox::OnImeComposition(const UiImeCompositionEvent& event)
	{
		if (_readOnly)
		{
			return true;
		}
		if (event.isResult)
		{
			_buffer.CommitComposition(event.text.ToView());
		}
		else if (event.text.IsEmpty())
		{
			_buffer.CancelComposition();
		}
		else
		{
			_buffer.SetComposition(event.text.ToView(), event.caret);
		}
		AfterEdit();
		return true;
	}

	void UiTextBox::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiTextBox::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	void UiTextBox::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		if (!focused)
		{
			_buffer.BreakUndoGroup();
			_buffer.CancelComposition();
			_dragSelecting = false;
		}
		ResetBlink();
		InvalidatePaint();
	}

	void UiTextBox::OnFocusedTick(const float deltaSeconds)
	{
		_sinceLastDown += deltaSeconds;
		_blinkSeconds += deltaSeconds;
		if (_blinkSeconds >= kBlinkPeriod)
		{
			_blinkSeconds = std::fmod(_blinkSeconds, kBlinkPeriod);
		}
		const bool visible{ _blinkSeconds < kBlinkPeriod * 0.5f };
		if (visible != _caretVisible)
		{
			_caretVisible = visible;
			InvalidatePaint();
		}
	}

	bool UiTextBox::OnPointerEvent(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Down:
		{
			if (event.button != MouseButton::Left)
			{
				return false;
			}
			const bool multi{ _sinceLastDown < kMultiClickSeconds
				&& std::fabs(event.position.GetX() - _lastDownPosition.GetX()) < kMultiClickDistance
				&& std::fabs(event.position.GetY() - _lastDownPosition.GetY()) < kMultiClickDistance };
			_clickCount = multi ? _clickCount + 1 : 1;
			_sinceLastDown = 0.0f;
			_lastDownPosition = event.position;
			const uint32_t offset{ HitTest(event.position) };
			if (_clickCount >= 3)
			{
				_buffer.SelectAll();
				_clickCount = 0;
			}
			else if (_clickCount == 2)
			{
				_buffer.SelectWordAt(offset);
			}
			else
			{
				_buffer.MoveTo(offset, /*select*/ false);
			}
			_dragSelecting = true;
			ResetBlink();
			InvalidatePaint();
			return true;
		}
		case UiPointerEventType::Move:
			if (_dragSelecting)
			{
				_buffer.MoveTo(HitTest(event.position), /*select*/ true);
				ScrollCaretIntoView();
				InvalidatePaint();
				return true;
			}
			return false;
		case UiPointerEventType::Up:
			if (event.button == MouseButton::Left && _dragSelecting)
			{
				_dragSelecting = false;
				return true;
			}
			return false;
		default:
			return false;
		}
	}

	//--- レイアウト / 描画

	Vector2f UiTextBox::MeasureContent(const UiConstraints& constraints)
	{
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		if (provider != nullptr && _cachedLineHeight <= 0.0f)
		{
			UiFontDesc font{};
			font.size = _style.fontSize;
			_cachedLineHeight = provider->MeasureText(u8"Ag", font, kUiUnbounded).GetY();
		}
		const float lineHeight{ LineHeight() };
		float width{ kDefaultWidth };
		if (constraints.HasBoundedWidth() && constraints.max.GetX() < width)
		{
			width = constraints.max.GetX();
		}
		float textHeight{ lineHeight };
		if (_multiLine)
		{
			// 内容に合わせて伸びる(最低 kMultiLineRows 行)。幅が決まってから折返し行数が決まるので概算。
			if (provider != nullptr)
			{
				UiFontDesc font{};
				font.size = _style.fontSize;
				const float wrap{ width - _style.padding.Horizontal() };
				const String display{ _buffer.GetDisplayText() };
				const float measured{ display.IsEmpty() ? lineHeight : provider->MeasureText(display.ToView(), font, wrap).GetY() };
				textHeight = measured;
			}
			const float minimum{ lineHeight * kMultiLineRows };
			textHeight = textHeight > minimum ? textHeight : minimum;
		}
		return Vector2f{ width, textHeight + _style.padding.Vertical() };
	}

	void UiTextBox::ArrangeContent(const UiRect& /*finalRect*/)
	{
		_shapeDirty = true;	// 折返し幅が変わりうる
	}

	void UiTextBox::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const bool enabled{ IsEnabledInHierarchy() };

		// 箱(背景+枠線=フォーカス/ホバー状態)
		{
			UiBoxEffects effects{};
			effects.borderThickness = _style.borderThickness;
			const LinearColor& border{ _focused ? _style.borderFocused : (_hovered ? _style.borderHovered : _style.border) };
			effects.borderColor = context.ApplyOpacity(ToVertexColor(border));
			const LinearColor& background{ !enabled ? _style.disabled : (_focused ? _style.backgroundFocused : _style.background) };
			context.DrawList().AddRoundedBox(rect, UiCornerRadii{ _style.cornerRadius }, context.ApplyOpacity(ToVertexColor(background)), effects);
		}

		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider == nullptr)
		{
			return;
		}
		EnsureShaped(*provider);
		if (_focused)
		{
			ScrollCaretIntoView();
		}

		const UiRect inner{ InnerRect() };
		const Vector2f origin{ TextOrigin() };
		UiDrawList& drawList{ context.DrawList() };
		drawList.PushClipRect(inner);

		const uint32_t textLength{ static_cast<uint32_t>(_shapedText.Len()) };
		// 選択
		if (!_shapedIsPlaceholder && _buffer.HasSelection() && !_buffer.HasComposition())
		{
			TArray<UiRect> rects;
			UiTextSelectionRects(_shaped, textLength,
				static_cast<uint32_t>(_buffer.GetSelectionStart()), static_cast<uint32_t>(_buffer.GetSelectionEnd()),
				LineHeight(), rects);
			const uint32_t color{ context.ApplyOpacity(ToVertexColor(_style.selection)) };
			for (const UiRect& selection : rects)
			{
				drawList.AddRect(selection.Offset(origin), color);
			}
		}
		// 文字
		{
			const LinearColor& textColor{ _shapedIsPlaceholder ? _style.placeholder : _style.text };
			const uint32_t color{ context.ApplyOpacity(ToVertexColor(textColor)) };
			for (const UiTextRun& run : _shaped.runs)
			{
				drawList.AddGlyphRun(Span<const UiGlyphQuad>{ run.glyphs.GetData(), run.glyphs.Num() }, origin, color, run.atlasTexture);
			}
		}
		// IME 未確定の下線
		if (_buffer.HasComposition() && !_shapedIsPlaceholder)
		{
			std::size_t start{ 0 };
			std::size_t end{ 0 };
			_buffer.GetCompositionRangeInDisplay(start, end);
			TArray<UiRect> rects;
			UiTextSelectionRects(_shaped, textLength, static_cast<uint32_t>(start), static_cast<uint32_t>(end), LineHeight(), rects);
			const uint32_t color{ context.ApplyOpacity(ToVertexColor(_style.composition)) };
			for (const UiRect& range : rects)
			{
				drawList.AddRect(UiRect{ range.Left() + origin.GetX(), range.Bottom() + origin.GetY() - 2.0f, range.Width(), 1.5f }, color);
			}
		}
		// キャレット
		if (_focused && enabled && _caretVisible && !_readOnly)
		{
			const UiRect caret{ GetCaretRect() };
			drawList.AddRect(UiRect{ caret.position, Vector2f{ 1.5f, caret.Height() } }, context.ApplyOpacity(ToVertexColor(_style.caret)));
		}
		drawList.PopClipRect();
	}
}
