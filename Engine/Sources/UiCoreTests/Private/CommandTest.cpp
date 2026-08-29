#include "FakeFontProvider.h"

#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	TEST(UiCommandTest, ChordStringRoundTrip)
	{
		String text;
		UiChordToString(InputChord{ Key::S, KeyModifier::Ctrl | KeyModifier::Shift }, text);
		EXPECT_TRUE(text.Equals(u8"Ctrl+Shift+S"));
		InputChord parsed{};
		EXPECT_TRUE(UiChordFromString(u8"ctrl+shift+s", parsed));
		EXPECT_EQ(parsed.key, Key::S);
		EXPECT_EQ(parsed.modifiers, KeyModifier::Ctrl | KeyModifier::Shift);
		EXPECT_TRUE(UiChordFromString(u8"Delete", parsed));
		EXPECT_EQ(parsed.key, Key::Delete);
		EXPECT_TRUE(UiChordFromString(u8"F5", parsed));
		EXPECT_EQ(parsed.key, Key::F5);
		EXPECT_FALSE(UiChordFromString(u8"Ctrl+", parsed));
		UiChordToString(InputChord{ Key::Delete, KeyModifier::None }, text);
		EXPECT_TRUE(text.Equals(u8"Delete"));
	}

	/** フォーカス文脈で Delete の意味が変わる: TextBox=文字削除(OnKeyEvent が先)、リスト側=コマンド。 */
	TEST(UiCommandTest, ChordRoutesToFocusedContextThenGlobal)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		UiCommandRegistry registry;
		const UiCommandId kDelete{ u8"edit.delete" };
		const UiCommandId kSave{ u8"file.save" };
		UiCommandDesc desc{};
		desc.id = kDelete;
		desc.label = String{ u8"削除" };
		desc.defaultChord = InputChord{ Key::Delete, KeyModifier::None };
		registry.Register(desc);
		desc.id = kSave;
		desc.label = String{ u8"保存" };
		desc.defaultChord = InputChord{ Key::S, KeyModifier::Ctrl };
		registry.Register(desc);
		int globalSaves{ 0 };
		int scopeDeletes{ 0 };
		int outerDeletes{ 0 };
		bool canDelete{ true };
		UiCommandHandler global{};
		global.execute = TDelegate<void()>::CreateLambda([&] { ++globalSaves; });
		registry.SetGlobalHandler(kSave, std::move(global));
		root.SetCommandRegistry(&registry);

		auto textBox{ TextBox().PreferredSize(Vector2f{ 200.0f, 26.0f }).Build() };
		UiTextBox* const textBoxPtr{ textBox.get() };
		auto listButton{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build() };	// 「リスト」役(focusable)
		UiButton* const listButtonPtr{ listButton.get() };
		root.SetContent(
			CommandScope().Handle(kDelete, [&] { ++outerDeletes; })	// 外側: 常に可
				.Children(VStack().Children(
					std::move(textBox),
					CommandScope().Handle(kDelete, [&] { ++scopeDeletes; }, [&] { return canDelete; })
						.Children(std::move(listButton))))
				.Build());
		root.UpdateLayout();
		UiInputDispatcher& d{ root.GetInputDispatcher() };
		UiCommandRouter& router{ root.GetCommandRouter() };

		// TextBox にフォーカス: Delete はテキスト編集(コマンドへは行かない)。Ctrl+S はテキストボックスが食う? → 未消費なのでグローバルへ。
		d.GetFocusManager().SetFocus(textBoxPtr);
		textBoxPtr->SetText(u8"ab");
		textBoxPtr->GetBuffer().MoveTo(0);
		EXPECT_TRUE(d.QueueKeyEvent(UiKeyEvent{ .key = Key::Delete }));
		d.Dispatch(kFrame);
		EXPECT_TRUE(textBoxPtr->GetText().Equals(u8"b"));
		EXPECT_EQ(scopeDeletes + outerDeletes, 0);
		EXPECT_TRUE(d.QueueKeyEvent(UiKeyEvent{ .key = Key::S, .modifiers = KeyModifier::Ctrl }));
		d.Dispatch(kFrame);
		EXPECT_EQ(globalSaves, 1);	// TextBox は Ctrl+S を消費しない → グローバルコマンドへ

		// リスト役にフォーカス: Delete は内側スコープのコマンド。
		d.GetFocusManager().SetFocus(listButtonPtr);
		EXPECT_TRUE(router.CanExecute(kDelete));
		EXPECT_EQ(router.Resolve(kDelete).provider, listButtonPtr->GetParent());
		EXPECT_TRUE(d.QueueKeyEvent(UiKeyEvent{ .key = Key::Delete }));
		d.Dispatch(kFrame);
		EXPECT_EQ(scopeDeletes, 1);
		EXPECT_EQ(outerDeletes, 0);
		// 内側が CanExecute でなければ外側へ譲る。
		canDelete = false;
		EXPECT_TRUE(d.QueueKeyEvent(UiKeyEvent{ .key = Key::Delete }));
		d.Dispatch(kFrame);
		EXPECT_EQ(scopeDeletes, 1);
		EXPECT_EQ(outerDeletes, 1);
		// 割り当てが無いキーは消費しない(ゲームへ流れる)。
		EXPECT_FALSE(d.QueueKeyEvent(UiKeyEvent{ .key = Key::F9 }));
		// フォーカス無し: 文脈は最前面レイヤーのルート(=外側スコープ)。
		d.GetFocusManager().SetFocus(nullptr);
		EXPECT_TRUE(router.Dispatch(kDelete));
		EXPECT_EQ(outerDeletes, 2);
	}

	TEST(UiCommandTest, MenuItemAndButtonReflectCommandState)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		UiCommandRegistry registry;
		const UiCommandId kToggle{ u8"view.grid" };
		const UiCommandId kRun{ u8"build.run" };
		UiCommandDesc desc{};
		desc.id = kToggle;
		desc.label = String{ u8"グリッド" };
		desc.defaultChord = InputChord{ Key::G, KeyModifier::Ctrl };
		registry.Register(desc);
		desc.id = kRun;
		desc.label = String{ u8"実行" };
		desc.defaultChord = InputChord{ Key::F5, KeyModifier::None };
		registry.Register(desc);
		root.SetCommandRegistry(&registry);
		bool grid{ true };
		bool canRun{ false };
		int runs{ 0 };
		auto runButton{ Button().PreferredSize(Vector2f{ 80.0f, 30.0f }).Command(kRun).Build() };
		UiButton* const runButtonPtr{ runButton.get() };
		root.SetContent(CommandScope().Anchors(UiAnchorPreset::Fill)
			.HandleToggle(kToggle, [&] { grid = !grid; }, [&] { return grid; })
			.Handle(kRun, [&] { ++runs; }, [&] { return canRun; })
			.Children(std::move(runButton)).Build());
		root.UpdateLayout();
		UiInputDispatcher& d{ root.GetInputDispatcher() };

		// メニュー: ラベル・ショートカット表記・チェック・有効がコマンドから写る。
		const UiPopupId id{ UiMenu::Open(root, Menu().CommandItem(kToggle).CommandItem(kRun).Build(), UiRect{ 10.0f, 10.0f, 50.0f, 20.0f }, UiPopupPlacement::Below) };
		root.UpdateLayout();
		const UiWidget* const frame{ root.GetPopupContent(id) };
		ASSERT_NE(frame, nullptr);
		const UiWidget* const menu{ frame->GetChildren()[0].get() };
		const UiMenuItem* const toggleItem{ static_cast<const UiMenuItem*>(menu->GetChildren()[0].get()) };
		const UiMenuItem* const runItem{ static_cast<const UiMenuItem*>(menu->GetChildren()[1].get()) };
		EXPECT_TRUE(toggleItem->GetLabel().Equals(u8"グリッド"));
		EXPECT_TRUE(toggleItem->IsChecked());
		EXPECT_TRUE(toggleItem->IsEnabled());
		EXPECT_FALSE(runItem->IsEnabled());	// CanExecute=false
		// 実行: 項目クリックでトグル(連鎖を閉じてから実行)。
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = toggleItem->GetArrangedRect().Center() });
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = toggleItem->GetArrangedRect().Center() });
		d.Dispatch(kFrame);
		EXPECT_FALSE(grid);
		EXPECT_EQ(root.GetOpenPopupCount(), 0u);
		root.UpdateLayout();

		// ボタン: CanExecute=false の間はクリックしても実行されない。
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = runButtonPtr->GetArrangedRect().Center() });
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = runButtonPtr->GetArrangedRect().Center() });
		d.Dispatch(kFrame);
		EXPECT_EQ(runs, 0);
		canRun = true;
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = runButtonPtr->GetArrangedRect().Center() });
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = runButtonPtr->GetArrangedRect().Center() });
		d.Dispatch(kFrame);
		EXPECT_EQ(runs, 1);
		// ショートカット(F5)でも同じコマンド。フォーカスはボタン(文脈=外側スコープ)。
		EXPECT_TRUE(d.QueueKeyEvent(UiKeyEvent{ .key = Key::F5 }));
		d.Dispatch(kFrame);
		EXPECT_EQ(runs, 2);
	}
}
