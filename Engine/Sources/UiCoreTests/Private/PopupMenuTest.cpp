#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiMenu.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	struct Fixture final
	{
		FakeFontProvider font;
		UiRoot root;
		UiButton* background{ nullptr };
		int backgroundClicks{ 0 };

		Fixture()
		{
			root.SetFontProvider(&font);
			root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
			auto button{ Button().Anchors(UiAnchorPreset::Fill).OnClick([this] { ++backgroundClicks; }).Build() };
			background = button.get();
			root.SetContent(Overlay().Children(std::move(button)).Build());
			root.UpdateLayout();
		}

		UiInputDispatcher& Dispatcher() { return root.GetInputDispatcher(); }
		void Click(const Vector2f position)
		{
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, position, MouseButton::Left });
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, position, MouseButton::Left });
			Dispatcher().Dispatch(kFrame);
		}
		void Move(const Vector2f position)
		{
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Move, position, MouseButton::Left });
			Dispatcher().Dispatch(kFrame);
		}
		void Key(const zen::Key key)
		{
			(void)Dispatcher().QueueKeyEvent(UiKeyEvent{ .key = key });
			Dispatcher().Dispatch(kFrame);
		}
		[[nodiscard]] std::size_t HostChildCount() const
		{
			const UiWidget* const host{ root.GetLayer(UiRoot::kPopupLayer) };
			return host != nullptr ? host->GetChildren().size() : 0;
		}
		/** ポップアップ id → UiPopup 枠の最初の子(メニュー本体)。 */
		[[nodiscard]] UiMenu* MenuOf(const UiPopupId id) const
		{
			const UiWidget* const frame{ root.GetPopupContent(id) };
			return frame != nullptr && !frame->GetChildren().empty() ? static_cast<UiMenu*>(frame->GetChildren()[0].get()) : nullptr;
		}
		[[nodiscard]] UiPopupId TopPopup()
		{
			const UiWidget* const modal{ root.GetInputDispatcher().GetTopModal() };
			return modal != nullptr ? root.FindPopupOf(*modal) : kUiPopupNone;
		}
	};

	TEST(UiPopupTest, PlacementFlipsAndClampsAndCloseIsDeferred)
	{
		Fixture f;
		UiPopupOptions options{};
		options.anchor = UiRect{ 50.0f, 40.0f, 80.0f, 20.0f };
		options.modal = false;
		const UiPopupId first{ f.root.OpenPopup(Overlay().PreferredSize(Vector2f{ 100.0f, 50.0f }).Build(), options) };
		options.anchor = UiRect{ 350.0f, 280.0f, 40.0f, 20.0f };
		const UiPopupId second{ f.root.OpenPopup(Overlay().PreferredSize(Vector2f{ 100.0f, 50.0f }).Build(), options) };
		f.root.UpdateLayout();

		EXPECT_EQ(f.root.GetPopupContent(first)->GetArrangedRect(), (UiRect{ 50.0f, 60.0f, 100.0f, 50.0f }));	// 真下
		EXPECT_EQ(f.root.GetPopupContent(second)->GetArrangedRect(), (UiRect{ 300.0f, 230.0f, 100.0f, 50.0f }));	// 上へ反転+右端クランプ
		EXPECT_EQ(f.root.GetOpenPopupCount(), 2u);

		f.root.ClosePopup(first);
		EXPECT_FALSE(f.root.IsPopupOpen(first));
		EXPECT_TRUE(f.root.IsPopupOpen(second));
		EXPECT_EQ(f.HostChildCount(), 2u);	// 破棄は遅延(配送中に閉じても安全)
		f.root.UpdateLayout();
		EXPECT_EQ(f.HostChildCount(), 1u);
		EXPECT_EQ(f.root.FindPopupOf(*f.root.GetPopupContent(second)), second);
	}

	TEST(UiPopupTest, ModalFrameClosesOnOutsideClickAndRestoresFocus)
	{
		Fixture f;
		f.Dispatcher().GetFocusManager().SetFocus(f.background);
		int inside{ 0 };
		auto frame{ std::make_unique<UiPopup>() };
		frame->AddChild(Button().PreferredSize(Vector2f{ 80.0f, 30.0f }).OnClick([&] { ++inside; }).Build());
		UiPopupOptions options{};
		options.anchor = UiRect{ 100.0f, 100.0f, 0.0f, 0.0f };
		options.placement = UiPopupPlacement::AtPoint;
		const UiPopupId id{ f.root.OpenPopup(std::move(frame), options) };
		f.root.UpdateLayout();
		EXPECT_EQ(f.root.GetInputDispatcher().GetTopModal(), f.root.GetPopupContent(id));
		EXPECT_NE(f.Dispatcher().GetFocusManager().GetFocused(), f.background);	// モーダル内へ

		f.Click(Vector2f{ 110.0f, 110.0f });	// 枠内(パディング 4)のボタン
		EXPECT_EQ(inside, 1);
		EXPECT_TRUE(f.root.IsPopupOpen(id));

		f.Click(Vector2f{ 10.0f, 10.0f });	// 外側 → 閉じる(背景には届かない)
		EXPECT_FALSE(f.root.IsPopupOpen(id));
		EXPECT_EQ(f.backgroundClicks, 0);
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), f.background);
		f.root.UpdateLayout();
		EXPECT_EQ(f.HostChildCount(), 0u);
	}

	TEST(UiMenuTest, ItemActivationClosesChainAndSubMenuOpensOnHover)
	{
		Fixture f;
		int activated{ 0 };
		bool checked{ false };
		const auto build{ [&]
		{
			return Menu()
				.Item(u8"Open", [&] { ++activated; }, u8"Ctrl+O")
				.CheckItem(u8"Check", checked, [&](const bool value) { checked = value; })
				.Separator()
				.SubMenu(u8"More", [&] { return Menu().Item(u8"Deep", [&] { activated += 10; }); })
				.Build();
		} };

		const UiPopupId id{ UiMenu::Open(f.root, build(), UiRect{ 20.0f, 20.0f, 60.0f, 20.0f }, UiPopupPlacement::Below) };
		f.root.UpdateLayout();
		UiMenu* const menu{ f.MenuOf(id) };
		ASSERT_NE(menu, nullptr);
		ASSERT_EQ(menu->GetChildren().size(), 4u);
		const UiRect openRect{ menu->GetChildren()[0]->GetArrangedRect() };
		EXPECT_GE(openRect.Top(), 40.0f);	// アンカーの下
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), menu->GetChildren()[0].get());	// 先頭項目へ

		// 項目クリック → 実行 → 連鎖ごと閉じる。
		f.Click(openRect.Center());
		EXPECT_EQ(activated, 1);
		EXPECT_EQ(f.root.GetOpenPopupCount(), 0u);
		f.root.UpdateLayout();

		// チェック項目はトグル。
		const UiPopupId id2{ UiMenu::Open(f.root, build(), UiRect{ 20.0f, 20.0f, 60.0f, 20.0f }, UiPopupPlacement::Below) };
		f.root.UpdateLayout();
		f.Click(f.MenuOf(id2)->GetChildren()[1]->GetArrangedRect().Center());
		EXPECT_TRUE(checked);
		EXPECT_EQ(f.root.GetOpenPopupCount(), 0u);
		f.root.UpdateLayout();

		// サブメニュー: ホバーで開き(2 段)、Escape は 1 段だけ閉じ、外側クリックは全部閉じる。
		const UiPopupId id3{ UiMenu::Open(f.root, build(), UiRect{ 20.0f, 20.0f, 60.0f, 20.0f }, UiPopupPlacement::Below) };
		f.root.UpdateLayout();
		UiMenu* const menu3{ f.MenuOf(id3) };
		const UiRect moreRect{ menu3->GetChildren()[3]->GetArrangedRect() };
		f.Move(moreRect.Center());
		EXPECT_TRUE(menu3->IsSubMenuOpen());
		EXPECT_EQ(f.root.GetOpenPopupCount(), 2u);
		f.root.UpdateLayout();
		const UiPopupId sub{ f.TopPopup() };
		EXPECT_NE(sub, id3);
		EXPECT_GE(f.root.GetPopupContent(sub)->GetArrangedRect().Left(), moreRect.Right());	// 右隣
		UiMenu* const subMenu{ f.MenuOf(sub) };
		ASSERT_NE(subMenu, nullptr);
		EXPECT_TRUE(subMenu->IsSubMenu());
		// 親項目はサブメニューが開いている間ハイライトされたまま(フォーカスはサブメニュー側)。
		UiMenuItem* const moreItem{ static_cast<UiMenuItem*>(menu3->GetChildren()[3].get()) };
		EXPECT_TRUE(moreItem->IsHighlighted());
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), subMenu->GetChildren()[0].get());
		// サブメニューが開いていても親メニューの兄弟項目はホバーできる → サブメニューが閉じ、兄弟へハイライトが移る。
		f.Move(openRect.Center());
		EXPECT_FALSE(menu3->IsSubMenuOpen());
		EXPECT_EQ(f.root.GetOpenPopupCount(), 1u);
		EXPECT_FALSE(moreItem->IsHighlighted());
		EXPECT_TRUE(static_cast<UiMenuItem*>(menu3->GetChildren()[0].get())->IsHighlighted());
		f.root.UpdateLayout();
		f.Move(moreRect.Center());	// 開き直して Escape の検証へ
		EXPECT_EQ(f.root.GetOpenPopupCount(), 2u);
		f.root.UpdateLayout();
		f.Key(Key::Escape);
		EXPECT_FALSE(menu3->IsSubMenuOpen());
		EXPECT_TRUE(f.root.IsPopupOpen(id3));
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), menu3->GetChildren()[3].get());	// 親項目へ戻る
		f.root.UpdateLayout();

		f.Key(Key::RightArrow);	// → でサブメニューを開き直す
		EXPECT_EQ(f.root.GetOpenPopupCount(), 2u);
		f.root.UpdateLayout();
		f.Click(f.MenuOf(f.TopPopup())->GetChildren()[0]->GetArrangedRect().Center());
		EXPECT_EQ(activated, 11);
		EXPECT_EQ(f.root.GetOpenPopupCount(), 0u);

		// 外側クリックで連鎖全体が閉じる(背景には届かない)。
		const UiPopupId id4{ UiMenu::Open(f.root, build(), UiRect{ 20.0f, 20.0f, 60.0f, 20.0f }, UiPopupPlacement::Below) };
		f.root.UpdateLayout();
		f.Move(f.MenuOf(id4)->GetChildren()[3]->GetArrangedRect().Center());
		EXPECT_EQ(f.root.GetOpenPopupCount(), 2u);
		f.root.UpdateLayout();
		f.Click(Vector2f{ 390.0f, 290.0f });
		EXPECT_EQ(f.root.GetOpenPopupCount(), 0u);
		EXPECT_EQ(f.backgroundClicks, 0);
	}

	TEST(UiMenuTest, MenuBarOpensBelowTitleAndToggles)
	{
		Fixture f;
		int fired{ 0 };
		auto bar{ MenuBar()
			.Menu(u8"File", [&] { return Menu().Item(u8"Quit", [&] { ++fired; }); })
			.Menu(u8"Edit", [&] { return Menu().Item(u8"Undo", [&] { ++fired; }); })
			.Build() };
		UiMenuBar* const barPtr{ bar.get() };
		f.root.SetLayer(UiRoot::kGameLayer, VStack().Children(std::move(bar)).Build());
		f.root.UpdateLayout();
		const UiRect fileRect{ barPtr->GetChildren()[0]->GetArrangedRect() };
		EXPECT_GT(fileRect.Width(), 0.0f);

		f.Click(fileRect.Center());
		EXPECT_TRUE(barPtr->IsMenuOpen());
		EXPECT_EQ(barPtr->GetOpenIndex(), 0u);
		f.root.UpdateLayout();
		const UiWidget* const frame{ f.root.GetPopupContent(f.TopPopup()) };
		ASSERT_NE(frame, nullptr);
		EXPECT_FLOAT_EQ(frame->GetArrangedRect().Top(), fileRect.Bottom());
		EXPECT_FLOAT_EQ(frame->GetArrangedRect().Left(), fileRect.Left());

		// 開いている間に隣のタイトルへホバー → 切り替わる(バーはモーダル中もヒットを許す)。
		const UiRect editRect{ barPtr->GetChildren()[1]->GetArrangedRect() };
		f.Move(editRect.Center());
		EXPECT_TRUE(barPtr->IsMenuOpen());
		EXPECT_EQ(barPtr->GetOpenIndex(), 1u);
		f.root.UpdateLayout();
		EXPECT_FLOAT_EQ(f.root.GetPopupContent(f.TopPopup())->GetArrangedRect().Left(), editRect.Left());
		f.Move(fileRect.Center());
		EXPECT_EQ(barPtr->GetOpenIndex(), 0u);
		f.root.UpdateLayout();

		// もう一度同じタイトルをクリック: トグルで閉じる。
		f.Click(fileRect.Center());
		EXPECT_FALSE(barPtr->IsMenuOpen());
		f.root.UpdateLayout();
		f.Click(fileRect.Center());
		f.root.UpdateLayout();
		f.Click(f.MenuOf(f.TopPopup())->GetChildren()[0]->GetArrangedRect().Center());
		EXPECT_EQ(fired, 1);
		EXPECT_FALSE(barPtr->IsMenuOpen());
	}

	TEST(UiToolTipTest, ShowsAfterHoverDelayAndHidesOnLeave)
	{
		Fixture f;
		auto button{ Button().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 100.0f, 40.0f }).ToolTip(u8"ヒント").Build() };
		f.root.SetLayer(UiRoot::kGameLayer, Overlay().Children(std::move(button)).Build());
		f.root.UpdateLayout();
		f.root.SetToolTipDelay(0.5f);

		f.Move(Vector2f{ 50.0f, 20.0f });
		f.root.TickAnimations(0.3f);
		EXPECT_FALSE(f.root.IsToolTipShown());
		f.root.TickAnimations(0.3f);
		EXPECT_TRUE(f.root.IsToolTipShown());
		f.root.UpdateLayout();
		// ツールチップはポインタの右下・ヒット透過(ホバー元が変わらない)。
		const UiWidget* const host{ f.root.GetLayer(UiRoot::kPopupLayer) };
		ASSERT_NE(host, nullptr);
		ASSERT_EQ(host->GetChildren().size(), 1u);
		const UiRect tip{ host->GetChildren()[0]->GetArrangedRect() };
		EXPECT_GE(tip.Left(), 60.0f);
		EXPECT_GE(tip.Top(), 40.0f);
		EXPECT_GT(tip.Width(), 0.0f);
		f.Move(Vector2f{ 51.0f, 21.0f });
		f.root.TickAnimations(0.1f);
		EXPECT_TRUE(f.root.IsToolTipShown());	// 少し動いても消えない

		f.Move(Vector2f{ 300.0f, 200.0f });
		f.root.TickAnimations(kFrame);
		EXPECT_FALSE(f.root.IsToolTipShown());
		f.root.UpdateLayout();
		EXPECT_EQ(host->GetChildren().size(), 0u);

		// 押下で消える(表示後にクリック)。
		f.Move(Vector2f{ 50.0f, 20.0f });
		f.root.TickAnimations(0.6f);
		EXPECT_TRUE(f.root.IsToolTipShown());
		f.Click(Vector2f{ 50.0f, 20.0f });
		f.root.TickAnimations(kFrame);
		EXPECT_FALSE(f.root.IsToolTipShown());
	}
}

namespace
{
	using namespace zen;
	using namespace zen::ui;

	/** ファイル D&D を受けるテスト用ウィジェット。 */
	class DropZone final : public UiWidget
	{
	public:
		int enters{ 0 };
		int overs{ 0 };
		int leaves{ 0 };
		int drops{ 0 };
		String lastPath;
		bool accept{ true };

		DropZone() { SetVisibility(UiVisibility::Visible); }

		[[nodiscard]] bool OnFileDrag(const UiFileDragEvent& event) override
		{
			switch (event.kind)
			{
			case UiFileDragKind::Enter: ++enters; break;
			case UiFileDragKind::Over: ++overs; break;
			case UiFileDragKind::Leave: ++leaves; break;
			case UiFileDragKind::Drop: ++drops; lastPath = event.paths.empty() ? StringView{} : event.paths[0]; break;
			}
			return accept;
		}
	};

	TEST(UiFileDragTest, EnterOverLeaveDropBubblesToAcceptingWidget)
	{
		UiRoot root;
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		auto zone{ std::make_unique<DropZone>() };
		zone->SetPreferredSize(Vector2f{ 100.0f, 100.0f });
		DropZone* const zonePtr{ zone.get() };
		auto inner{ Button().PreferredSize(Vector2f{ 100.0f, 100.0f }).Build() };	// 受け入れないヒット先(バブリングでゾーンへ)
		auto zoneOverlay{ Overlay().Children(std::move(inner)).Build() };
		root.SetContent(Overlay().Children(std::move(zone)).Build());
		// ゾーンは 0,0-100,100。
		root.UpdateLayout();
		UiInputDispatcher& d{ root.GetInputDispatcher() };
		const StringView path{ u8"C:/a.png" };
		const UiFileDragEvent enter{ UiFileDragKind::Enter, Vector2f{ 50.0f, 50.0f }, Span<const StringView>{ &path, 1 } };
		EXPECT_TRUE(d.DispatchFileDrag(enter));
		EXPECT_EQ(zonePtr->enters, 1);
		EXPECT_EQ(d.GetFileDragTarget(), zonePtr);
		const UiFileDragEvent over{ UiFileDragKind::Over, Vector2f{ 60.0f, 60.0f }, Span<const StringView>{ &path, 1 } };
		EXPECT_TRUE(d.DispatchFileDrag(over));
		EXPECT_EQ(zonePtr->overs, 1);
		// ゾーンの外へ → Leave、受け入れ先なし。
		const UiFileDragEvent outside{ UiFileDragKind::Over, Vector2f{ 300.0f, 200.0f }, Span<const StringView>{ &path, 1 } };
		EXPECT_FALSE(d.DispatchFileDrag(outside));
		EXPECT_EQ(zonePtr->leaves, 1);
		EXPECT_EQ(d.GetFileDragTarget(), nullptr);
		// 戻ってドロップ。
		const UiFileDragEvent drop{ UiFileDragKind::Drop, Vector2f{ 10.0f, 10.0f }, Span<const StringView>{ &path, 1 } };
		EXPECT_TRUE(d.DispatchFileDrag(drop));
		EXPECT_EQ(zonePtr->enters, 2);
		EXPECT_EQ(zonePtr->drops, 1);
		EXPECT_TRUE(zonePtr->lastPath.Equals(u8"C:/a.png"));
		EXPECT_EQ(d.GetFileDragTarget(), nullptr);
		// 受け入れない場合。
		zonePtr->accept = false;
		EXPECT_FALSE(d.DispatchFileDrag(enter));
		EXPECT_EQ(d.GetFileDragTarget(), nullptr);
		(void)zoneOverlay;
	}

	TEST(UiDialogTest, OpensCenteredModalWithButtonsAndEscapeCancels)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		int background{ 0 };
		root.SetContent(Overlay().Children(Button().Anchors(UiAnchorPreset::Fill).OnClick([&] { ++background; })).Build());
		root.UpdateLayout();
		std::size_t result{ 99 };
		const StringView buttons[]{ u8"OK", u8"Cancel" };
		UiDialogDesc desc{};
		desc.title = u8"確認";
		desc.message = u8"保存しますか?";
		desc.buttons = Span<const StringView>{ buttons, 2 };
		desc.width = 200.0f;
		const UiPopupId id{ UiOpenDialog(root, desc, TDelegate<void(std::size_t)>::CreateLambda([&](const std::size_t index) { result = index; })) };
		root.UpdateLayout();
		const UiWidget* const frame{ root.GetPopupContent(id) };
		ASSERT_NE(frame, nullptr);
		const UiRect rect{ frame->GetArrangedRect() };
		EXPECT_NEAR(rect.Center().GetX(), 200.0f, 1.0f);	// 中央
		EXPECT_NEAR(rect.Center().GetY(), 150.0f, 1.0f);
		UiInputDispatcher& d{ root.GetInputDispatcher() };
		// 外側クリックでは閉じない(背景にも届かない)。
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = Vector2f{ 5.0f, 5.0f } });
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = Vector2f{ 5.0f, 5.0f } });
		d.Dispatch(1.0f / 60.0f);
		EXPECT_TRUE(root.IsPopupOpen(id));
		EXPECT_EQ(background, 0);
		// Enter = 既定ボタン(OK=0)。
		(void)d.QueueKeyEvent(UiKeyEvent{ .key = Key::Enter });
		d.Dispatch(1.0f / 60.0f);
		EXPECT_EQ(result, 0u);
		EXPECT_FALSE(root.IsPopupOpen(id));
		root.UpdateLayout();
		// Escape = キャンセル。
		const UiPopupId id2{ UiOpenDialog(root, desc, TDelegate<void(std::size_t)>::CreateLambda([&](const std::size_t index) { result = index; })) };
		root.UpdateLayout();
		(void)d.QueueKeyEvent(UiKeyEvent{ .key = Key::Escape });
		d.Dispatch(1.0f / 60.0f);
		EXPECT_EQ(result, kUiDialogCancelled);
		EXPECT_FALSE(root.IsPopupOpen(id2));
	}
}
