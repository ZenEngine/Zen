#include <ZnUiCore/Text/UiTextEditBuffer.h>
#include <gtest/gtest.h>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	[[nodiscard]] bool TextIs(const UiTextEditBuffer& buffer, const StringView expected)
	{
		return buffer.GetText().Equals(expected);
	}

	TEST(UiTextEditBufferTest, InsertAndCaretMovementByGrapheme)
	{
		UiTextEditBuffer buffer{};
		buffer.Insert(u8"ab");
		buffer.InsertCodePoint(0x3042);	// あ
		buffer.Insert(u8"é");			// e + U+0301(2 コードポイント・1 書記素)
		EXPECT_TRUE(TextIs(buffer, u8"abあé"));
		EXPECT_EQ(buffer.GetCaret(), buffer.Length());

		buffer.MoveLeft();
		EXPECT_EQ(buffer.GetCaret(), 5u);	// é(3 バイト)の前
		buffer.MoveLeft();
		EXPECT_EQ(buffer.GetCaret(), 2u);	// あ(3 バイト)の前
		buffer.MoveRight();
		EXPECT_EQ(buffer.GetCaret(), 5u);
		buffer.MoveLineStart();
		EXPECT_EQ(buffer.GetCaret(), 0u);
		buffer.MoveLineEnd();
		EXPECT_EQ(buffer.GetCaret(), buffer.Length());
	}

	TEST(UiTextEditBufferTest, SelectionReplaceAndDelete)
	{
		UiTextEditBuffer buffer{};
		buffer.SetText(u8"hello world");
		buffer.MoveTo(0);
		buffer.MoveWordRight(/*select*/ true);	// "hello " を選択
		EXPECT_TRUE(buffer.HasSelection());
		EXPECT_TRUE(buffer.GetSelectedText().Equals(u8"hello "));

		buffer.Insert(u8"H");	// 選択置換
		EXPECT_TRUE(TextIs(buffer, u8"Hworld"));
		EXPECT_FALSE(buffer.HasSelection());
		EXPECT_EQ(buffer.GetCaret(), 1u);

		buffer.DeleteForward();
		EXPECT_TRUE(TextIs(buffer, u8"Horld"));
		buffer.DeleteBackward();
		EXPECT_TRUE(TextIs(buffer, u8"orld"));
		buffer.SelectAll();
		buffer.DeleteSelection();
		EXPECT_TRUE(buffer.IsEmpty());
	}

	TEST(UiTextEditBufferTest, WordMovementHandlesCjkAndPunctuation)
	{
		UiTextEditBuffer buffer{};
		buffer.SetText(u8"foo_bar, 日本 baz");
		buffer.MoveTo(0);
		buffer.MoveWordRight();
		EXPECT_EQ(buffer.GetCaret(), 7u);	// "foo_bar" の直後(',' の前)
		buffer.MoveWordRight();
		EXPECT_EQ(buffer.GetCaret(), 9u);	// ", " を越えて 日 の前
		buffer.MoveWordRight();
		EXPECT_EQ(buffer.GetCaret(), 12u);	// CJK は 1 文字ずつ
		buffer.MoveWordRight();
		EXPECT_EQ(buffer.GetCaret(), 16u);	// 本 + 空白を越えて baz の前
		buffer.MoveWordLeft();
		EXPECT_EQ(buffer.GetCaret(), 12u);
		buffer.MoveWordLeft();
		EXPECT_EQ(buffer.GetCaret(), 9u);

		buffer.SelectWordAt(2);
		EXPECT_TRUE(buffer.GetSelectedText().Equals(u8"foo_bar"));
	}

	TEST(UiTextEditBufferTest, UndoGroupsConsecutiveTyping)
	{
		UiTextEditBuffer buffer{};
		buffer.Insert(u8"a");
		buffer.Insert(u8"b");
		buffer.Insert(u8"c");
		buffer.MoveLeft();		// 移動でグループが切れる
		buffer.Insert(u8"X");
		EXPECT_TRUE(TextIs(buffer, u8"abXc"));

		buffer.Undo();
		EXPECT_TRUE(TextIs(buffer, u8"abc"));
		EXPECT_EQ(buffer.GetCaret(), 2u);
		buffer.Undo();
		EXPECT_TRUE(buffer.IsEmpty());	// "abc" は 1 グループ
		EXPECT_FALSE(buffer.CanUndo());
		buffer.Redo();
		EXPECT_TRUE(TextIs(buffer, u8"abc"));
		buffer.Redo();
		EXPECT_TRUE(TextIs(buffer, u8"abXc"));
		EXPECT_FALSE(buffer.CanRedo());

		// 連続 Backspace も 1 グループ。
		buffer.MoveDocumentEnd();
		buffer.DeleteBackward();
		buffer.DeleteBackward();
		EXPECT_TRUE(TextIs(buffer, u8"ab"));
		buffer.Undo();
		EXPECT_TRUE(TextIs(buffer, u8"abXc"));
		// 新しい入力で redo は捨てられる。
		buffer.Insert(u8"!");
		EXPECT_FALSE(buffer.CanRedo());
	}

	TEST(UiTextEditBufferTest, SingleLineDropsNewlinesAndMaxLengthTruncates)
	{
		UiTextEditBuffer buffer{};
		buffer.Insert(u8"one\ntwo");
		EXPECT_TRUE(TextIs(buffer, u8"onetwo"));
		EXPECT_FALSE(buffer.InsertNewLine());

		buffer.SetMultiLine(true);
		buffer.SetText(u8"");
		buffer.Insert(u8"a");
		EXPECT_TRUE(buffer.InsertNewLine());
		buffer.Insert(u8"b");
		EXPECT_TRUE(TextIs(buffer, u8"a\nb"));
		buffer.MoveLineStart();
		EXPECT_EQ(buffer.GetCaret(), 2u);

		UiTextEditBuffer limited{};
		limited.SetMaxLength(4);
		limited.Insert(u8"ab");
		limited.Insert(u8"あい");	// 3 バイト×2 → 2 バイト分しか入らない=コードポイント境界で 0 文字
		EXPECT_TRUE(TextIs(limited, u8"ab"));
		limited.Insert(u8"cd");
		EXPECT_TRUE(TextIs(limited, u8"abcd"));
	}

	TEST(UiTextEditBufferTest, CompositionIsSeparateUntilCommitted)
	{
		UiTextEditBuffer buffer{};
		buffer.SetText(u8"ab");
		buffer.MoveTo(1);
		buffer.SetComposition(u8"にほ", 3);
		EXPECT_TRUE(buffer.HasComposition());
		EXPECT_TRUE(TextIs(buffer, u8"ab"));	// 本文は変わらない
		EXPECT_TRUE(buffer.GetDisplayText().ToView().Equals(u8"aにほb"));
		std::size_t start{ 0 };
		std::size_t end{ 0 };
		buffer.GetCompositionRangeInDisplay(start, end);
		EXPECT_EQ(start, 1u);
		EXPECT_EQ(end, 7u);
		EXPECT_EQ(buffer.GetDisplayCaret(), 4u);	// 未確定文字列内のキャレット(3 バイト)

		// 未確定中の編集は無視される。
		buffer.Insert(u8"x");
		buffer.DeleteBackward();
		EXPECT_TRUE(TextIs(buffer, u8"ab"));

		buffer.CommitComposition(u8"日本");
		EXPECT_FALSE(buffer.HasComposition());
		EXPECT_TRUE(TextIs(buffer, u8"a日本b"));
		EXPECT_EQ(buffer.GetCaret(), 7u);
		buffer.Undo();
		EXPECT_TRUE(TextIs(buffer, u8"ab"));

		buffer.SetComposition(u8"x", 1);
		buffer.CancelComposition();
		EXPECT_TRUE(TextIs(buffer, u8"ab"));
		EXPECT_FALSE(buffer.HasComposition());
	}
}
