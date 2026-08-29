#include <ZnUiCore/Text/UiTextEditBuffer.h>
#include <ZnUiCore/Text/UiUnicode.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] uint32_t PeekCodePoint(const StringView text, const std::size_t offset) noexcept
		{
			std::size_t cursor{ offset };
			return UiDecodeUtf8(text, cursor);
		}

		[[nodiscard]] uint32_t PeekPreviousCodePoint(const StringView text, const std::size_t offset) noexcept
		{
			if (offset == 0)
			{
				return 0;
			}
			const std::size_t start{ UiAlignToCodePoint(text, offset - 1) };
			return PeekCodePoint(text, start);
		}

		/** テキストから '\\n' を落とす(単一行用)。 */
		void AppendWithoutNewlines(String& out, const StringView text)
		{
			std::size_t runStart{ 0 };
			for (std::size_t i{ 0 }; i < text.Len(); ++i)
			{
				if (text[i] == u8'\n' || text[i] == u8'\r')
				{
					out.Append(text.SubStr(runStart, i - runStart));
					runStart = i + 1;
				}
			}
			out.Append(text.SubStr(runStart));
		}
	}

	StringView UiTextEditBuffer::GetSelectedText() const noexcept
	{
		const std::size_t start{ GetSelectionStart() };
		return _text.ToView().SubStr(start, GetSelectionEnd() - start);
	}

	void UiTextEditBuffer::SetText(const StringView text)
	{
		_text = String{};
		if (_multiLine)
		{
			_text.Append(text);
		}
		else
		{
			AppendWithoutNewlines(_text, text);
		}
		_composition = String{};
		_caret = _anchor = _text.Len();
		_undo.Reset();
		_redo.Reset();
		_openGroup = GroupKind::None;
		++_revision;
	}

	void UiTextEditBuffer::SetCaretInternal(const std::size_t offset, const bool select) noexcept
	{
		_caret = UiAlignToCodePoint(_text.ToView(), offset > _text.Len() ? _text.Len() : offset);
		if (!select)
		{
			_anchor = _caret;
		}
		_openGroup = GroupKind::None;	// 移動は undo グループを区切る
	}

	void UiTextEditBuffer::MoveTo(const std::size_t offset, const bool select)
	{
		SetCaretInternal(offset, select);
	}

	void UiTextEditBuffer::SelectAll()
	{
		_anchor = 0;
		_caret = _text.Len();
		_openGroup = GroupKind::None;
	}

	void UiTextEditBuffer::SelectRange(const std::size_t anchor, const std::size_t caret)
	{
		const StringView text{ _text.ToView() };
		_anchor = UiAlignToCodePoint(text, anchor > text.Len() ? text.Len() : anchor);
		_caret = UiAlignToCodePoint(text, caret > text.Len() ? text.Len() : caret);
		_openGroup = GroupKind::None;
	}

	void UiTextEditBuffer::MoveLeft(const bool select)
	{
		if (!select && HasSelection())
		{
			SetCaretInternal(GetSelectionStart(), false);
			return;
		}
		SetCaretInternal(UiPrevGraphemeBoundary(_text.ToView(), _caret), select);
	}

	void UiTextEditBuffer::MoveRight(const bool select)
	{
		if (!select && HasSelection())
		{
			SetCaretInternal(GetSelectionEnd(), false);
			return;
		}
		SetCaretInternal(UiNextGraphemeBoundary(_text.ToView(), _caret), select);
	}

	std::size_t UiTextEditBuffer::WordLeftFrom(std::size_t offset) const noexcept
	{
		const StringView text{ _text.ToView() };
		// 直前の空白を飛ばし、その前の同種(単語 or 非単語)の連なりを飛ばす。CJK は 1 文字ずつ。
		while (offset > 0 && UiIsWhitespace(PeekPreviousCodePoint(text, offset)))
		{
			offset = UiAlignToCodePoint(text, offset - 1);
		}
		if (offset == 0)
		{
			return 0;
		}
		const uint32_t first{ PeekPreviousCodePoint(text, offset) };
		if (UiIsCjk(first) || first == '\n')
		{
			return UiAlignToCodePoint(text, offset - 1);
		}
		const bool word{ UiIsWordChar(first) };
		while (offset > 0)
		{
			const uint32_t cp{ PeekPreviousCodePoint(text, offset) };
			if (UiIsWhitespace(cp) || UiIsCjk(cp) || cp == '\n' || UiIsWordChar(cp) != word)
			{
				break;
			}
			offset = UiAlignToCodePoint(text, offset - 1);
		}
		return offset;
	}

	std::size_t UiTextEditBuffer::WordRightFrom(std::size_t offset) const noexcept
	{
		const StringView text{ _text.ToView() };
		const std::size_t length{ text.Len() };
		if (offset >= length)
		{
			return length;
		}
		const uint32_t first{ PeekCodePoint(text, offset) };
		if (UiIsCjk(first) || first == '\n')
		{
			std::size_t next{ offset };
			(void)UiDecodeUtf8(text, next);
			offset = next;
		}
		else
		{
			const bool word{ UiIsWordChar(first) };
			while (offset < length)
			{
				std::size_t next{ offset };
				const uint32_t cp{ UiDecodeUtf8(text, next) };
				if (UiIsWhitespace(cp) || UiIsCjk(cp) || cp == '\n' || UiIsWordChar(cp) != word)
				{
					break;
				}
				offset = next;
			}
		}
		// 後続の空白を飛ばす(次の単語の先頭へ)。
		while (offset < length)
		{
			std::size_t next{ offset };
			if (!UiIsWhitespace(UiDecodeUtf8(text, next)))
			{
				break;
			}
			offset = next;
		}
		return offset;
	}

	void UiTextEditBuffer::MoveWordLeft(const bool select)
	{
		SetCaretInternal(WordLeftFrom(_caret), select);
	}

	void UiTextEditBuffer::MoveWordRight(const bool select)
	{
		SetCaretInternal(WordRightFrom(_caret), select);
	}

	std::size_t UiTextEditBuffer::LineStartFrom(std::size_t offset) const noexcept
	{
		const StringView text{ _text.ToView() };
		while (offset > 0 && text[offset - 1] != u8'\n')
		{
			--offset;
		}
		return offset;
	}

	std::size_t UiTextEditBuffer::LineEndFrom(std::size_t offset) const noexcept
	{
		const StringView text{ _text.ToView() };
		while (offset < text.Len() && text[offset] != u8'\n')
		{
			++offset;
		}
		return offset;
	}

	void UiTextEditBuffer::MoveLineStart(const bool select)
	{
		SetCaretInternal(LineStartFrom(_caret), select);
	}

	void UiTextEditBuffer::MoveLineEnd(const bool select)
	{
		SetCaretInternal(LineEndFrom(_caret), select);
	}

	void UiTextEditBuffer::MoveDocumentStart(const bool select)
	{
		SetCaretInternal(0, select);
	}

	void UiTextEditBuffer::MoveDocumentEnd(const bool select)
	{
		SetCaretInternal(_text.Len(), select);
	}

	void UiTextEditBuffer::SelectWordAt(const std::size_t offset)
	{
		const StringView text{ _text.ToView() };
		const std::size_t aligned{ UiAlignToCodePoint(text, offset > text.Len() ? text.Len() : offset) };
		if (aligned >= text.Len())
		{
			SelectRange(WordLeftFrom(aligned), aligned);
			return;
		}
		const uint32_t cp{ PeekCodePoint(text, aligned) };
		if (UiIsWhitespace(cp))
		{
			// 空白上: 連続する空白を選択。
			std::size_t start{ aligned };
			while (start > 0 && UiIsWhitespace(PeekPreviousCodePoint(text, start)))
			{
				start = UiAlignToCodePoint(text, start - 1);
			}
			std::size_t end{ aligned };
			while (end < text.Len())
			{
				std::size_t next{ end };
				if (!UiIsWhitespace(UiDecodeUtf8(text, next)))
				{
					break;
				}
				end = next;
			}
			SelectRange(start, end);
			return;
		}
		// 単語の内側: 左端は WordLeft(aligned+1 文字)、右端は同種の連なりの終端(空白は含めない)。
		std::size_t next{ aligned };
		(void)UiDecodeUtf8(text, next);
		const std::size_t start{ WordLeftFrom(next) };
		std::size_t end{ next };
		if (!UiIsCjk(cp))
		{
			const bool word{ UiIsWordChar(cp) };
			while (end < text.Len())
			{
				std::size_t after{ end };
				const uint32_t c{ UiDecodeUtf8(text, after) };
				if (UiIsWhitespace(c) || UiIsCjk(c) || c == '\n' || UiIsWordChar(c) != word)
				{
					break;
				}
				end = after;
			}
		}
		SelectRange(start, end);
	}

	void UiTextEditBuffer::ApplyRaw(const std::size_t start, const std::size_t end, const StringView text)
	{
		const StringView current{ _text.ToView() };
		String rebuilt{};
		rebuilt.Append(current.SubStr(0, start));
		rebuilt.Append(text);
		rebuilt.Append(current.SubStr(end));
		_text = std::move(rebuilt);
		++_revision;
	}

	void UiTextEditBuffer::Replace(
		const std::size_t start, const std::size_t end, const StringView text, const GroupKind kind, const std::size_t caretAfter)
	{
		const StringView current{ _text.ToView() };
		String removed{ current.SubStr(start, end - start) };
		const std::size_t caretBefore{ _caret };
		const std::size_t anchorBefore{ _anchor };

		ApplyRaw(start, end, text);
		_caret = _anchor = caretAfter;
		_redo.Reset();

		// 連続入力/連続削除は直前レコードへ併合する(undo が 1 文字ずつにならない)。
		if (kind != GroupKind::None && kind == _openGroup && !_undo.IsEmpty())
		{
			EditRecord& last{ _undo[_undo.Num() - 1] };
			const bool contiguousInsert{ kind == GroupKind::Insert && removed.IsEmpty()
				&& start == last.offset + last.inserted.Len() };
			const bool contiguousBackspace{ kind == GroupKind::DeleteBackward && text.IsEmpty()
				&& end == last.offset && last.inserted.IsEmpty() };
			const bool contiguousDelete{ kind == GroupKind::DeleteForward && text.IsEmpty()
				&& start == last.offset && last.inserted.IsEmpty() };
			if (contiguousInsert)
			{
				last.inserted.Append(text);
				last.caretAfter = _caret;
				last.anchorAfter = _anchor;
				return;
			}
			if (contiguousBackspace)
			{
				String merged{ removed };
				merged.Append(last.removed.ToView());
				last.removed = std::move(merged);
				last.offset = start;
				last.caretAfter = _caret;
				last.anchorAfter = _anchor;
				return;
			}
			if (contiguousDelete)
			{
				last.removed.Append(removed.ToView());
				last.caretAfter = _caret;
				last.anchorAfter = _anchor;
				return;
			}
		}
		EditRecord& record{ _undo.Emplace() };
		record.offset = start;
		record.removed = std::move(removed);
		record.inserted = String{ text };
		record.caretBefore = caretBefore;
		record.anchorBefore = anchorBefore;
		record.caretAfter = _caret;
		record.anchorAfter = _anchor;
		_openGroup = kind;
	}

	void UiTextEditBuffer::Insert(const StringView text)
	{
		if (HasComposition())
		{
			return;
		}
		String filtered{};
		if (_multiLine)
		{
			filtered.Append(text);
		}
		else
		{
			AppendWithoutNewlines(filtered, text);
		}
		const std::size_t start{ GetSelectionStart() };
		const std::size_t end{ GetSelectionEnd() };
		if (_maxLength > 0)
		{
			const std::size_t remaining{ _text.Len() - (end - start) };
			const std::size_t room{ remaining < _maxLength ? _maxLength - remaining : 0 };
			if (filtered.Len() > room)
			{
				filtered = String{ filtered.ToView().SubStr(0, UiAlignToCodePoint(filtered.ToView(), room)) };
			}
		}
		if (filtered.IsEmpty() && start == end)
		{
			return;
		}
		// 選択置換は独立した 1 操作(前後の連続入力と併合しない)。
		const GroupKind kind{ start == end ? GroupKind::Insert : GroupKind::None };
		Replace(start, end, filtered.ToView(), kind, start + filtered.Len());
		if (kind == GroupKind::None)
		{
			_openGroup = GroupKind::Insert;	// 直後の連続入力はここへ併合してよい
		}
	}

	void UiTextEditBuffer::InsertCodePoint(const uint32_t codePoint)
	{
		char8_t bytes[4]{};
		const std::size_t length{ UiEncodeUtf8(codePoint, bytes) };
		Insert(StringView{ bytes, length });
	}

	bool UiTextEditBuffer::InsertNewLine()
	{
		if (!_multiLine)
		{
			return false;
		}
		Insert(u8"\n");
		return true;
	}

	void UiTextEditBuffer::DeleteSelection()
	{
		if (HasComposition() || !HasSelection())
		{
			return;
		}
		const std::size_t start{ GetSelectionStart() };
		Replace(start, GetSelectionEnd(), StringView{}, GroupKind::None, start);
	}

	void UiTextEditBuffer::DeleteBackward()
	{
		if (HasComposition())
		{
			return;
		}
		if (HasSelection())
		{
			DeleteSelection();
			return;
		}
		if (_caret == 0)
		{
			return;
		}
		const std::size_t start{ UiPrevGraphemeBoundary(_text.ToView(), _caret) };
		Replace(start, _caret, StringView{}, GroupKind::DeleteBackward, start);
	}

	void UiTextEditBuffer::DeleteForward()
	{
		if (HasComposition())
		{
			return;
		}
		if (HasSelection())
		{
			DeleteSelection();
			return;
		}
		if (_caret >= _text.Len())
		{
			return;
		}
		const std::size_t end{ UiNextGraphemeBoundary(_text.ToView(), _caret) };
		Replace(_caret, end, StringView{}, GroupKind::DeleteForward, _caret);
	}

	void UiTextEditBuffer::DeleteWordBackward()
	{
		if (HasComposition())
		{
			return;
		}
		if (HasSelection())
		{
			DeleteSelection();
			return;
		}
		const std::size_t start{ WordLeftFrom(_caret) };
		if (start < _caret)
		{
			Replace(start, _caret, StringView{}, GroupKind::None, start);
		}
	}

	void UiTextEditBuffer::DeleteWordForward()
	{
		if (HasComposition())
		{
			return;
		}
		if (HasSelection())
		{
			DeleteSelection();
			return;
		}
		const std::size_t end{ WordRightFrom(_caret) };
		if (end > _caret)
		{
			Replace(_caret, end, StringView{}, GroupKind::None, _caret);
		}
	}

	void UiTextEditBuffer::Undo()
	{
		if (_undo.IsEmpty() || HasComposition())
		{
			return;
		}
		EditRecord record{ std::move(_undo[_undo.Num() - 1]) };
		_undo.SwapRemove(_undo.Num() - 1);
		ApplyRaw(record.offset, record.offset + record.inserted.Len(), record.removed.ToView());
		_caret = record.caretBefore;
		_anchor = record.anchorBefore;
		_redo.Add(std::move(record));
		_openGroup = GroupKind::None;
	}

	void UiTextEditBuffer::Redo()
	{
		if (_redo.IsEmpty() || HasComposition())
		{
			return;
		}
		EditRecord record{ std::move(_redo[_redo.Num() - 1]) };
		_redo.SwapRemove(_redo.Num() - 1);
		ApplyRaw(record.offset, record.offset + record.removed.Len(), record.inserted.ToView());
		_caret = record.caretAfter;
		_anchor = record.anchorAfter;
		_undo.Add(std::move(record));
		_openGroup = GroupKind::None;
	}

	void UiTextEditBuffer::SetComposition(const StringView text, const std::size_t caretInComposition)
	{
		if (!HasComposition() && HasSelection())
		{
			DeleteSelection();	// 未確定入力の開始は選択を置換する
		}
		_composition = String{ text };
		_compositionCaret = caretInComposition > text.Len() ? text.Len() : caretInComposition;
		_openGroup = GroupKind::None;
	}

	void UiTextEditBuffer::CommitComposition(const StringView text)
	{
		_composition = String{};
		_compositionCaret = 0;
		if (!text.IsEmpty())
		{
			const std::size_t start{ GetSelectionStart() };
			Replace(start, GetSelectionEnd(), text, GroupKind::None, start + text.Len());
		}
	}

	void UiTextEditBuffer::CancelComposition()
	{
		_composition = String{};
		_compositionCaret = 0;
	}

	String UiTextEditBuffer::GetDisplayText() const
	{
		if (!HasComposition())
		{
			return String{ _text.ToView() };
		}
		const StringView text{ _text.ToView() };
		String display{};
		display.Append(text.SubStr(0, _caret));
		display.Append(_composition.ToView());
		display.Append(text.SubStr(_caret));
		return display;
	}

	void UiTextEditBuffer::GetCompositionRangeInDisplay(std::size_t& outStart, std::size_t& outEnd) const noexcept
	{
		outStart = _caret;
		outEnd = _caret + _composition.Len();
	}

	std::size_t UiTextEditBuffer::GetDisplayCaret() const noexcept
	{
		return HasComposition() ? _caret + _compositionCaret : _caret;
	}
}
