#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	/** テスト用: 文字入力を受けるウィジェット(TextBox の最小形)。 */
	class TextSink final : public UiWidget
	{
	public:
		String received;
		String composition;
		int keyDowns{ 0 };
		bool consumeKeys{ false };

		TextSink()
		{
			SetFocusable(true);
			SetVisibility(UiVisibility::Visible);
		}

		[[nodiscard]] bool WantsTextInput() const noexcept override { return true; }
		[[nodiscard]] CursorShape GetCursorShape() const noexcept override { return CursorShape::TextInput; }

		[[nodiscard]] bool OnTextInput(const UiTextInputEvent& event) override
		{
			const char8_t bytes[2]{ static_cast<char8_t>(event.codePoint), 0 };
			received.Append(StringView{ bytes });
			return true;
		}

		[[nodiscard]] bool OnImeComposition(const UiImeCompositionEvent& event) override
		{
			composition = event.isResult ? String{} : event.text;
			if (event.isResult)
			{
				received.Append(event.text.ToView());
			}
			return true;
		}

		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override
		{
			keyDowns += event.pressed ? 1 : 0;
			return consumeKeys;
		}
	};

	/** テスト用: 軽量モーダル(外側クリック/Escape で dismiss 通知を数える)。配置は Overlay。 */
	class Popup final : public UiOverlay
	{
	public:
		int dismissed{ 0 };
		void OnLightDismiss(UiDismissReason) override { ++dismissed; }
	};

	TEST(UiKeyDispatchTest, TextInputGoesToFocusedSinkOnly)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		auto sink{ std::make_unique<TextSink>() };
		sink->SetPreferredSize(Vector2f{ 100.0f, 20.0f });
		TextSink* const sinkPtr{ sink.get() };
		root.SetContent(Overlay().Children(std::move(sink)).Build());
		root.UpdateLayout();
		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };

		// フォーカスが無い間は文字入力を消費しない。
		EXPECT_FALSE(dispatcher.QueueTextInput('x'));
		EXPECT_FALSE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::A }));
		EXPECT_FALSE(dispatcher.WantsTextInput());

		dispatcher.GetFocusManager().SetFocus(sinkPtr);
		EXPECT_TRUE(dispatcher.WantsTextInput());
		EXPECT_TRUE(dispatcher.QueueTextInput('h'));
		EXPECT_TRUE(dispatcher.QueueTextInput('i'));
		EXPECT_TRUE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::A }));	// 文字入力中は全キーを UI が受ける
		EXPECT_TRUE(dispatcher.QueueImeComposition(u8"に", 3, false));
		EXPECT_TRUE(dispatcher.QueueImeComposition(u8"日", 0, true));
		dispatcher.Dispatch(kFrame);
		EXPECT_TRUE(sinkPtr->received.ToView().Equals(u8"hi日"));
		EXPECT_TRUE(sinkPtr->composition.IsEmpty());	// 確定で未確定は消える
		EXPECT_EQ(sinkPtr->keyDowns, 1);
	}

	TEST(UiKeyDispatchTest, UnconsumedTabAndArrowsNavigate)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		auto first{ Button().PreferredSize(Vector2f{ 50.0f, 20.0f }).Build() };
		auto second{ Button().PreferredSize(Vector2f{ 50.0f, 20.0f }).Build() };
		UiButton* const firstPtr{ first.get() };
		UiButton* const secondPtr{ second.get() };
		root.SetContent(VStack().Children(std::move(first), std::move(second)).Build());
		root.UpdateLayout();
		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		UiFocusManager& focus{ dispatcher.GetFocusManager() };

		// フォーカスが無ければナビキーも消費しない(HUD 中の矢印はゲームのもの)。
		EXPECT_FALSE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::Tab }));
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(focus.GetFocused(), nullptr);

		focus.SetFocus(firstPtr);
		EXPECT_TRUE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::Tab }));
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(focus.GetFocused(), secondPtr);
		EXPECT_TRUE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::Tab, .modifiers = KeyModifier::Shift }));
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(focus.GetFocused(), firstPtr);
		EXPECT_TRUE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::DownArrow }));
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(focus.GetFocused(), secondPtr);
		// 文字キーは消費しない。
		EXPECT_FALSE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::A }));
	}

	TEST(UiKeyDispatchTest, ModalRestrictsHitTestAndNavigationAndRestoresFocus)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		int backgroundClicks{ 0 };
		auto background{ Button().PreferredSize(Vector2f{ 200.0f, 200.0f }).OnClick([&] { ++backgroundClicks; }).Build() };
		UiButton* const backgroundPtr{ background.get() };
		int popupClicks{ 0 };
		auto popupButton{ Button().PreferredSize(Vector2f{ 40.0f, 20.0f }).OnClick([&] { ++popupClicks; }).Build() };
		auto popup{ std::make_unique<Popup>() };
		popup->SetAnchors(UiAnchorPreset::TopLeft);
		popup->SetAnchorOffset(Vector2f{ 100.0f, 100.0f });
		popup->SetPreferredSize(Vector2f{ 40.0f, 20.0f });
		Popup* const popupPtr{ popup.get() };
		popup->AddChild(std::move(popupButton));
		root.SetContent(Overlay().Children(std::move(background), std::move(popup)).Build());
		root.UpdateLayout();
		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		UiFocusManager& focus{ dispatcher.GetFocusManager() };
		focus.SetFocus(backgroundPtr);

		dispatcher.PushModal(*popupPtr, /*lightDismiss*/ true);
		EXPECT_EQ(dispatcher.GetTopModal(), popupPtr);
		EXPECT_NE(focus.GetFocused(), backgroundPtr);	// モーダル内の最初の focusable へ
		EXPECT_EQ(dispatcher.GetNavigationRoot(), popupPtr);

		// 外側クリック: 消費はする(ゲームへ流さない)が背景ボタンには届かず、dismiss 通知が出る。
		EXPECT_TRUE(dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 10.0f, 10.0f }, MouseButton::Left }));
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 10.0f, 10.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(backgroundClicks, 0);
		EXPECT_EQ(popupPtr->dismissed, 1);

		// 内側クリックは届く。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 110.0f, 110.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 110.0f, 110.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(popupClicks, 1);

		// Escape も dismiss 通知(消費する)。
		EXPECT_TRUE(dispatcher.QueueKeyEvent(UiKeyEvent{ .key = Key::Escape }));
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(popupPtr->dismissed, 2);

		// Pop で以前のフォーカスへ戻る。
		dispatcher.PopModal(*popupPtr);
		EXPECT_EQ(dispatcher.GetTopModal(), nullptr);
		EXPECT_EQ(focus.GetFocused(), backgroundPtr);
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 10.0f, 10.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 10.0f, 10.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(backgroundClicks, 1);
	}

	TEST(UiKeyDispatchTest, CursorShapeFollowsHitAndCapture)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
		auto sink{ std::make_unique<TextSink>() };
		sink->SetPreferredSize(Vector2f{ 100.0f, 20.0f });
		root.SetContent(Overlay().Children(std::move(sink)).Build());
		root.UpdateLayout();
		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };

		EXPECT_EQ(dispatcher.QueryCursorShape(Vector2f{ 10.0f, 10.0f }), CursorShape::TextInput);
		EXPECT_EQ(dispatcher.QueryCursorShape(Vector2f{ 150.0f, 150.0f }), CursorShape::Arrow);

		// 押下中(キャプチャ)は外へ出てもキャプチャ元のカーソル。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 10.0f, 10.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(dispatcher.QueryCursorShape(Vector2f{ 150.0f, 150.0f }), CursorShape::TextInput);
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 150.0f, 150.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(dispatcher.QueryCursorShape(Vector2f{ 150.0f, 150.0f }), CursorShape::Arrow);
	}
}
