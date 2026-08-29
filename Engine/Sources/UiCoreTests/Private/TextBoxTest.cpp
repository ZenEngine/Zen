#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiClipboard.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiTextBox.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	class FakeClipboard final : public IUiClipboard
	{
	public:
		String stored;
		bool GetText(String& out) override
		{
			out = stored;
			return true;
		}
		void SetText(const StringView text) override { stored = text; }
	};

	/** 200x26 のテキストボックスを左上に置いた root(FakeFont: 1 バイト = 8px、行高 16)。 */
	struct Fixture final
	{
		FakeFontProvider font;
		FakeClipboard clipboard;
		UiRoot root;
		UiTextBox* box{ nullptr };
		UiButton* button{ nullptr };
		int changed{ 0 };
		String submitted;
		String lastText;

		explicit Fixture(const bool multiLine = false)
		{
			root.SetFontProvider(&font);
			root.SetClipboard(&clipboard);
			root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
			auto textBox{ TextBox().FontSize(16.0f).MultiLine(multiLine).PreferredSize(Vector2f{ 200.0f, 0.0f })
				.OnTextChanged([this](const StringView text) { ++changed; lastText = text; })
				.OnSubmit([this](const StringView text) { submitted = text; })
				.Build() };
			box = textBox.get();
			auto after{ Button().PreferredSize(Vector2f{ 60.0f, 20.0f }).Build() };
			button = after.get();
			root.SetContent(VStack().Children(std::move(textBox), std::move(after)).Build());
			root.UpdateLayout();
		}

		UiInputDispatcher& Dispatcher() { return root.GetInputDispatcher(); }
		void Focus() { Dispatcher().GetFocusManager().SetFocus(box); }
		void Key(const zen::Key key, const KeyModifier modifiers = KeyModifier::None)
		{
			(void)Dispatcher().QueueKeyEvent(UiKeyEvent{ .key = key, .modifiers = modifiers });
			Dispatcher().Dispatch(kFrame);
		}
		void Type(const StringView text)
		{
			for (std::size_t i{ 0 }; i < text.Len(); ++i)
			{
				(void)Dispatcher().QueueTextInput(static_cast<uint32_t>(static_cast<unsigned char>(text[i])));
			}
			Dispatcher().Dispatch(kFrame);
		}
		void Click(const Vector2f position)
		{
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, position, MouseButton::Left });
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, position, MouseButton::Left });
			Dispatcher().Dispatch(kFrame);
		}
		/** 描画 1 回(整形キャッシュを作る=キャレット矩形が正しくなる)。 */
		void Paint()
		{
			root.UpdateLayout();
			UiDrawList list;
			(void)root.PaintIfNeeded(list);
		}
	};

	TEST(UiTextBoxTest, TypingNotifiesAndEnterSubmits)
	{
		Fixture f;
		EXPECT_EQ(f.box->GetArrangedRect().Height(), 26.0f);	// 行高 16 + パディング 5+5
		f.Focus();
		EXPECT_TRUE(f.Dispatcher().WantsTextInput());
		f.Type(u8"ab");
		EXPECT_TRUE(f.box->GetText().Equals(u8"ab"));
		EXPECT_EQ(f.changed, 2);
		EXPECT_TRUE(f.lastText.Equals(u8"ab"));

		f.Paint();
		// キャレット: 内側左端 8 + 2 バイト × 8px。IME 候補窓もここに出る。
		const UiRect caret{ f.box->GetImeCaretRect() };
		EXPECT_FLOAT_EQ(caret.Left(), 24.0f);
		EXPECT_FLOAT_EQ(caret.Top(), 5.0f);
		EXPECT_FLOAT_EQ(caret.Height(), 16.0f);

		f.Key(Key::Enter);
		EXPECT_TRUE(f.submitted.Equals(u8"ab"));
		EXPECT_TRUE(f.box->GetText().Equals(u8"ab"));	// 単一行は改行しない
	}

	TEST(UiTextBoxTest, KeysSelectionClipboardAndUndo)
	{
		Fixture f;
		f.box->SetText(u8"hello world");
		EXPECT_EQ(f.changed, 0);	// SetText(モデル→UI)は通知しない
		f.Focus();

		f.Key(Key::Home);
		f.Key(Key::End, KeyModifier::Shift);
		EXPECT_TRUE(f.box->GetBuffer().GetSelectedText().Equals(u8"hello world"));
		f.Key(Key::C, KeyModifier::Ctrl);
		EXPECT_TRUE(f.clipboard.stored.Equals(u8"hello world"));

		f.Key(Key::End);
		f.Key(Key::V, KeyModifier::Ctrl);
		EXPECT_TRUE(f.box->GetText().Equals(u8"hello worldhello world"));
		f.Key(Key::Z, KeyModifier::Ctrl);
		EXPECT_TRUE(f.box->GetText().Equals(u8"hello world"));
		f.Key(Key::Y, KeyModifier::Ctrl);
		EXPECT_TRUE(f.box->GetText().Equals(u8"hello worldhello world"));

		f.Key(Key::Home);
		f.Key(Key::RightArrow, KeyModifier::Ctrl);	// 単語右 → "hello " の後
		EXPECT_EQ(f.box->GetBuffer().GetCaret(), 6u);
		f.Key(Key::Backspace, KeyModifier::Ctrl);	// 単語削除
		EXPECT_TRUE(f.box->GetText().Equals(u8"worldhello world"));

		f.Key(Key::A, KeyModifier::Ctrl);
		f.Key(Key::X, KeyModifier::Ctrl);
		EXPECT_TRUE(f.box->GetText().IsEmpty());
		EXPECT_TRUE(f.clipboard.stored.Equals(u8"worldhello world"));
	}

	TEST(UiTextBoxTest, MouseCaretAndDragSelection)
	{
		Fixture f;
		f.box->SetText(u8"abcdef");
		f.Paint();
		// 内側左端 8px。グリフ i は [8+8i, 8+8(i+1))。x=25 は 'c' の前半 → キャレット 2。
		f.Click(Vector2f{ 25.0f, 13.0f });
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), f.box);
		EXPECT_EQ(f.box->GetBuffer().GetCaret(), 2u);
		EXPECT_FALSE(f.box->GetBuffer().HasSelection());

		// ドラッグ: 25 → 49('f' の前半)で [2,5) を選択(時間を進めてダブルクリック判定を外す)。
		f.root.TickAnimations(1.0f);
		(void)f.Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 25.0f, 13.0f }, MouseButton::Left });
		(void)f.Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Move, Vector2f{ 49.0f, 13.0f }, MouseButton::Left });
		(void)f.Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 49.0f, 13.0f }, MouseButton::Left });
		f.Dispatcher().Dispatch(kFrame);
		EXPECT_TRUE(f.box->GetBuffer().GetSelectedText().Equals(u8"cde"));
		EXPECT_EQ(f.Dispatcher().QueryCursorShape(Vector2f{ 25.0f, 13.0f }), CursorShape::TextInput);
	}

	TEST(UiTextBoxTest, ImeCompositionIsShownThenCommitted)
	{
		Fixture f;
		f.Focus();
		f.Type(u8"x");
		EXPECT_TRUE(f.Dispatcher().QueueImeComposition(u8"か", 3, false));
		f.Dispatcher().Dispatch(kFrame);
		EXPECT_TRUE(f.box->GetBuffer().HasComposition());
		EXPECT_TRUE(f.box->GetText().Equals(u8"x"));	// 本文は未変更
		EXPECT_TRUE(f.box->GetBuffer().GetDisplayText().ToView().Equals(u8"xか"));
		// 未確定中の文字キーは食うだけ(本文に入らない)。
		f.Key(Key::A);
		EXPECT_TRUE(f.box->GetText().Equals(u8"x"));

		(void)f.Dispatcher().QueueImeComposition(u8"漢", 0, true);
		f.Dispatcher().Dispatch(kFrame);
		EXPECT_FALSE(f.box->GetBuffer().HasComposition());
		EXPECT_TRUE(f.box->GetText().Equals(u8"x漢"));
		EXPECT_EQ(f.changed, 2);	// 'x' と確定

		// フォーカス喪失で未確定は捨てる。
		(void)f.Dispatcher().QueueImeComposition(u8"あ", 3, false);
		f.Dispatcher().Dispatch(kFrame);
		f.Dispatcher().GetFocusManager().SetFocus(nullptr);
		EXPECT_FALSE(f.box->GetBuffer().HasComposition());
		EXPECT_TRUE(f.box->GetText().Equals(u8"x漢"));
	}

	TEST(UiTextBoxTest, MultiLineEnterInsertsNewLineAndGrows)
	{
		Fixture f{ /*multiLine*/ true };
		EXPECT_EQ(f.box->GetArrangedRect().Height(), 16.0f * 4.0f + 10.0f);	// 最低 4 行
		f.Focus();
		f.Type(u8"a");
		f.Key(Key::Enter);
		f.Type(u8"b");
		EXPECT_TRUE(f.box->GetText().Equals(u8"a\nb"));
		EXPECT_TRUE(f.submitted.IsEmpty());
		f.Key(Key::Enter, KeyModifier::Ctrl);	// Ctrl+Enter で submit
		EXPECT_TRUE(f.submitted.Equals(u8"a\nb"));
	}

	TEST(UiTextBoxTest, TabLeavesTextBoxAndReadOnlyBlocksEdits)
	{
		Fixture f;
		f.Focus();
		f.Type(u8"q");
		f.Key(Key::Tab);
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), f.button);
		EXPECT_FALSE(f.Dispatcher().WantsTextInput());

		f.box->SetReadOnly(true);
		f.Focus();
		f.Type(u8"zz");
		f.Key(Key::Backspace);
		EXPECT_TRUE(f.box->GetText().Equals(u8"q"));
		f.Key(Key::A, KeyModifier::Ctrl);
		f.Key(Key::C, KeyModifier::Ctrl);	// 読み取り専用でもコピーはできる
		EXPECT_TRUE(f.clipboard.stored.Equals(u8"q"));
	}
}
