#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstddef>
#include <cstdint>

namespace zen::ui
{
	/**
	* ウィジェット非依存のテキスト編集モデル(TextBox / NumericBox / 将来のコードエディタが共有)。
	*
	* - UTF-8 本文 + キャレット + アンカー(選択の起点。キャレット==アンカーで選択なし)。
	*   位置は常にコードポイント境界(操作は書記素単位で動く)。
	* - undo/redo: 連続した文字入力・連続した Backspace はそれぞれ 1 グループに併合する。
	*   キャレット移動やグループ種別の変化で区切る(BreakUndoGroup)。
	* - IME: 未確定文字列(composition)は本文とは別に保持し、表示用テキスト(GetDisplayText)で
	*   キャレット位置に差し込む。確定で本文へ挿入、取消で捨てる。未確定中の編集操作は無視する。
	* - 単一行では '\\n' を受け付けない(Insert が落とす)。
	* - 純粋な状態機械(描画・入力・クリップボード I/O は呼び側)。
	*/
	class ZNUICORE_API UiTextEditBuffer final
	{
	public:
		UiTextEditBuffer() = default;

		//--- 本文/設定

		void SetText(StringView text);	// 選択解除・キャレット末尾・undo 履歴クリア
		[[nodiscard]] StringView GetText() const noexcept { return _text.ToView(); }
		[[nodiscard]] bool IsEmpty() const noexcept { return _text.IsEmpty(); }
		[[nodiscard]] std::size_t Length() const noexcept { return _text.Len(); }

		void SetMultiLine(const bool multiLine) noexcept { _multiLine = multiLine; }
		[[nodiscard]] bool IsMultiLine() const noexcept { return _multiLine; }

		/** 最大バイト長(0=無制限)。超える挿入は切り詰める(コードポイント境界で)。 */
		void SetMaxLength(const std::size_t maxLength) noexcept { _maxLength = maxLength; }

		//--- キャレット/選択

		[[nodiscard]] std::size_t GetCaret() const noexcept { return _caret; }
		[[nodiscard]] std::size_t GetAnchor() const noexcept { return _anchor; }
		[[nodiscard]] bool HasSelection() const noexcept { return _caret != _anchor; }
		[[nodiscard]] std::size_t GetSelectionStart() const noexcept { return _caret < _anchor ? _caret : _anchor; }
		[[nodiscard]] std::size_t GetSelectionEnd() const noexcept { return _caret < _anchor ? _anchor : _caret; }
		[[nodiscard]] StringView GetSelectedText() const noexcept;

		/** キャレットを置く(select=true でアンカーを保持=選択拡張)。位置はコードポイント境界へ揃える。 */
		void MoveTo(std::size_t offset, bool select = false);
		void SelectAll();
		void ClearSelection() noexcept { _anchor = _caret; }
		void SelectRange(std::size_t anchor, std::size_t caret);

		void MoveLeft(bool select = false);		// 書記素単位。選択中で非拡張なら選択の左端へ
		void MoveRight(bool select = false);
		void MoveWordLeft(bool select = false);
		void MoveWordRight(bool select = false);
		void MoveLineStart(bool select = false);	// 現在行('\\n' 区切り)の先頭
		void MoveLineEnd(bool select = false);
		void MoveDocumentStart(bool select = false);
		void MoveDocumentEnd(bool select = false);

		/** offset を含む単語を選択(ダブルクリック)。 */
		void SelectWordAt(std::size_t offset);

		//--- 編集(全て undo 可能。選択があれば置換する)

		void Insert(StringView text);
		void InsertCodePoint(uint32_t codePoint);
		void DeleteBackward();	// Backspace(書記素 / 選択)
		void DeleteForward();	// Delete
		void DeleteWordBackward();
		void DeleteWordForward();
		void DeleteSelection();
		bool InsertNewLine();	// 複数行のみ true

		//--- undo/redo

		[[nodiscard]] bool CanUndo() const noexcept { return !_undo.IsEmpty(); }
		[[nodiscard]] bool CanRedo() const noexcept { return !_redo.IsEmpty(); }
		void Undo();
		void Redo();
		/** 次の編集を新しい undo グループにする(フォーカス喪失・一定時間経過などで呼ぶ)。 */
		void BreakUndoGroup() noexcept { _openGroup = GroupKind::None; }

		//--- IME(未確定文字列)

		void SetComposition(StringView text, std::size_t caretInComposition);
		void CommitComposition(StringView text);	// 未確定を捨て、text を本文へ挿入
		void CancelComposition();
		[[nodiscard]] bool HasComposition() const noexcept { return !_composition.IsEmpty(); }
		[[nodiscard]] StringView GetComposition() const noexcept { return _composition.ToView(); }

		/** 表示用テキスト(本文に未確定文字列をキャレット位置で差し込んだもの)。 */
		[[nodiscard]] String GetDisplayText() const;
		/** 表示用テキストでの未確定範囲 [start, end)(無ければ start==end)。 */
		void GetCompositionRangeInDisplay(std::size_t& outStart, std::size_t& outEnd) const noexcept;
		/** 表示用テキストでのキャレット位置(未確定中は未確定文字列内のキャレット)。 */
		[[nodiscard]] std::size_t GetDisplayCaret() const noexcept;

		//--- 変更検出

		/** 本文が変わるたびに進む(バインディング/再整形の判定用)。 */
		[[nodiscard]] uint64_t GetRevision() const noexcept { return _revision; }

	private:
		enum class GroupKind : uint8_t
		{
			None,
			Insert,
			DeleteBackward,
			DeleteForward,
		};

		struct EditRecord final
		{
			std::size_t offset{ 0 };
			String removed;
			String inserted;
			std::size_t caretBefore{ 0 };
			std::size_t anchorBefore{ 0 };
			std::size_t caretAfter{ 0 };
			std::size_t anchorAfter{ 0 };
		};

		/** [start, end) を text で置換し、undo 記録する。kind が開いているグループと同じなら併合。 */
		void Replace(std::size_t start, std::size_t end, StringView text, GroupKind kind, std::size_t caretAfter);
		void ApplyRaw(std::size_t start, std::size_t end, StringView text);
		[[nodiscard]] std::size_t WordLeftFrom(std::size_t offset) const noexcept;
		[[nodiscard]] std::size_t WordRightFrom(std::size_t offset) const noexcept;
		[[nodiscard]] std::size_t LineStartFrom(std::size_t offset) const noexcept;
		[[nodiscard]] std::size_t LineEndFrom(std::size_t offset) const noexcept;
		void SetCaretInternal(std::size_t offset, bool select) noexcept;

		String _text;
		String _composition;
		std::size_t _compositionCaret{ 0 };
		std::size_t _caret{ 0 };
		std::size_t _anchor{ 0 };
		std::size_t _maxLength{ 0 };
		TArray<EditRecord> _undo;
		TArray<EditRecord> _redo;
		GroupKind _openGroup{ GroupKind::None };
		uint64_t _revision{ 0 };
		bool _multiLine{ false };
	};
}
