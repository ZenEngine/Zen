#include "FakeFontProvider.h"

#include <ZnCore/Reflection/Cast.h>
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

	struct Fixture final
	{
		FakeFontProvider font;
		UiRoot root;

		Fixture()
		{
			root.SetFontProvider(&font);
			root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		}

		void Set(std::unique_ptr<UiWidget> content)
		{
			root.SetContent(std::move(content));
			root.UpdateLayout();
		}
		UiInputDispatcher& Dispatcher() { return root.GetInputDispatcher(); }
		void Down(const Vector2f p) { (void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, p, MouseButton::Left }); Dispatcher().Dispatch(kFrame); }
		void Move(const Vector2f p) { (void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Move, p, MouseButton::Left }); Dispatcher().Dispatch(kFrame); }
		void Up(const Vector2f p) { (void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, p, MouseButton::Left }); Dispatcher().Dispatch(kFrame); }
		void Click(const Vector2f p) { Down(p); Up(p); }
	};

	TEST(UiGridTest, AutoPixelStarTracksAndSpans)
	{
		Fixture f;
		auto a{ Overlay().PreferredSize(Vector2f{ 50.0f, 20.0f }).GridCell(0, 0).Build() };
		auto b{ Overlay().PreferredSize(Vector2f{ 10.0f, 10.0f }).GridCell(0, 1).Build() };
		auto c{ Overlay().PreferredSize(Vector2f{ 10.0f, 30.0f }).GridCell(1, 0, 1, 3).Align(UiAlignment::Stretch).Build() };
		UiWidget* const aPtr{ a.get() };
		UiWidget* const bPtr{ b.get() };
		UiWidget* const cPtr{ c.get() };
		f.Set(Grid().Anchors(UiAnchorPreset::Fill)
			.Columns({ UiGridLength::Auto(), UiGridLength::Star(1.0f), UiGridLength::Pixel(100.0f) })
			.Rows({ UiGridLength::Auto(), UiGridLength::Star() })
			.Spacing(Vector2f{ 10.0f, 0.0f })
			.Children(std::move(a), std::move(b), std::move(c)).Build());

		// 列: Auto=50, Pixel=100, spacing 2×10 → Star = 400-50-100-20 = 230。
		EXPECT_EQ(aPtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 50.0f, 20.0f }));
		// 横は既定 Start = 望む幅(10)。Stretch 指定でセル幅。
		EXPECT_EQ(bPtr->GetArrangedRect(), (UiRect{ 60.0f, 0.0f, 10.0f, 20.0f }));
		bPtr->SetCrossAlignment(UiAlignment::Stretch);
		f.root.UpdateLayout();
		EXPECT_EQ(bPtr->GetArrangedRect(), (UiRect{ 60.0f, 0.0f, 230.0f, 20.0f }));
		// 行 1 は Star = 300-20 = 280。3 列スパン = 全幅。
		EXPECT_EQ(cPtr->GetArrangedRect(), (UiRect{ 0.0f, 20.0f, 400.0f, 280.0f }));
	}

	TEST(UiDockPanelTest, DocksInOrderAndLastFills)
	{
		Fixture f;
		auto top{ Overlay().PreferredSize(Vector2f{ 0.0f, 30.0f }).Dock(UiDock::Top).Build() };
		auto left{ Overlay().PreferredSize(Vector2f{ 80.0f, 0.0f }).Dock(UiDock::Left).Build() };
		auto bottom{ Overlay().PreferredSize(Vector2f{ 0.0f, 20.0f }).Dock(UiDock::Bottom).Build() };
		auto fill{ Overlay().Build() };
		UiWidget* const topPtr{ top.get() };
		UiWidget* const leftPtr{ left.get() };
		UiWidget* const bottomPtr{ bottom.get() };
		UiWidget* const fillPtr{ fill.get() };
		f.Set(DockPanel().Anchors(UiAnchorPreset::Fill).Children(std::move(top), std::move(left), std::move(bottom), std::move(fill)).Build());
		EXPECT_EQ(topPtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 400.0f, 30.0f }));
		EXPECT_EQ(leftPtr->GetArrangedRect(), (UiRect{ 0.0f, 30.0f, 80.0f, 270.0f }));
		EXPECT_EQ(bottomPtr->GetArrangedRect(), (UiRect{ 80.0f, 280.0f, 320.0f, 20.0f }));
		EXPECT_EQ(fillPtr->GetArrangedRect(), (UiRect{ 80.0f, 30.0f, 320.0f, 250.0f }));
	}

	TEST(UiWrapPanelTest, WrapsToNextLine)
	{
		Fixture f;
		TArray<UiWidget*> items;
		auto panel{ WrapPanel().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 100.0f, 0.0f }).Spacing(Vector2f{ 5.0f, 5.0f }) };
		auto wrap{ std::move(panel).Build() };
		for (int i{ 0 }; i < 5; ++i)
		{
			auto item{ Overlay().PreferredSize(Vector2f{ 30.0f, 10.0f }).Build() };
			items.Add(item.get());
			wrap->AddChild(std::move(item));
		}
		UiWidget* const wrapPtr{ wrap.get() };
		f.Set(Overlay().Children(std::move(wrap)).Build());
		// 幅 100: 30+5+30+5+30=100 → 3 個/行。2 行目に 2 個。
		EXPECT_EQ(items[0]->GetArrangedRect().position, (Vector2f{ 0.0f, 0.0f }));
		EXPECT_EQ(items[2]->GetArrangedRect().position, (Vector2f{ 70.0f, 0.0f }));
		EXPECT_EQ(items[3]->GetArrangedRect().position, (Vector2f{ 0.0f, 15.0f }));
		EXPECT_FLOAT_EQ(wrapPtr->GetArrangedRect().Height(), 25.0f);
	}

	TEST(UiSplitterTest, DragDividerResizesAndClamps)
	{
		Fixture f;
		float resized{ -1.0f };
		auto first{ Overlay().Build() };
		auto second{ Overlay().Build() };
		UiWidget* const firstPtr{ first.get() };
		UiWidget* const secondPtr{ second.get() };
		auto splitter{ Splitter().Anchors(UiAnchorPreset::Fill).FirstLength(100.0f).MinLengths(50.0f, 50.0f)
			.OnResized([&](const float length) { resized = length; })
			.Children(std::move(first), std::move(second)).Build() };
		UiSplitter* const splitterPtr{ splitter.get() };
		f.Set(Overlay().Children(std::move(splitter)).Build());
		EXPECT_EQ(firstPtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 100.0f, 300.0f }));
		EXPECT_FLOAT_EQ(secondPtr->GetArrangedRect().Left(), 106.0f);	// 仕切り 6px
		EXPECT_EQ(f.Dispatcher().QueryCursorShape(Vector2f{ 103.0f, 150.0f }), CursorShape::Arrow);	// ホバー前

		f.Move(Vector2f{ 103.0f, 150.0f });
		EXPECT_EQ(f.Dispatcher().QueryCursorShape(Vector2f{ 103.0f, 150.0f }), CursorShape::ResizeEW);
		f.Down(Vector2f{ 103.0f, 150.0f });
		f.Move(Vector2f{ 203.0f, 150.0f });
		f.root.UpdateLayout();
		EXPECT_FLOAT_EQ(splitterPtr->GetFirstLength(), 200.0f);
		EXPECT_FLOAT_EQ(resized, 200.0f);
		EXPECT_FLOAT_EQ(firstPtr->GetArrangedRect().Width(), 200.0f);
		// 右端を越えてもクランプ(400-6-50=344)。
		f.Move(Vector2f{ 500.0f, 150.0f });
		f.Up(Vector2f{ 500.0f, 150.0f });
		EXPECT_FLOAT_EQ(splitterPtr->GetFirstLength(), 344.0f);
		EXPECT_FALSE(splitterPtr->IsDragging());
	}

	TEST(UiScrollBarTest, DragThumbScrollsScrollBox)
	{
		Fixture f;
		auto box{ ScrollBox().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 200.0f, 100.0f })
			.Children(Overlay().PreferredSize(Vector2f{ 100.0f, 400.0f })).Build() };
		UiScrollBox* const boxPtr{ box.get() };
		f.Set(Overlay().Children(std::move(box)).Build());
		UiScrollBar& bar{ boxPtr->GetScrollBar() };
		EXPECT_EQ(bar.GetVisibility(), UiVisibility::Visible);
		EXPECT_FLOAT_EQ(bar.GetMaxValue(), 300.0f);
		const UiRect thumb{ bar.GetThumbRect() };
		EXPECT_FLOAT_EQ(thumb.Height(), 25.0f);	// 100 × (100/400)
		EXPECT_FLOAT_EQ(thumb.Left(), 190.0f);	// 右端 -8 -2

		// つまみを 30px ドラッグ → 30/75 × 300 = 120。
		const Vector2f grab{ thumb.Center() };
		f.Down(grab);
		f.Move(Vector2f{ grab.GetX(), grab.GetY() + 30.0f });
		f.root.UpdateLayout();
		EXPECT_FLOAT_EQ(boxPtr->GetScrollOffset(), 120.0f);
		f.Up(Vector2f{ grab.GetX(), grab.GetY() + 30.0f });
		// トラッククリック(つまみの下)= 1 ページ進む。
		f.Click(Vector2f{ 194.0f, 95.0f });
		f.root.UpdateLayout();
		EXPECT_FLOAT_EQ(boxPtr->GetScrollOffset(), 220.0f);

		// 収まるようになれば自動で消える(ビューポートも広げる=Overlay は望むサイズを制約でクランプする)。
		f.root.SetViewportSize(Vector2f{ 400.0f, 800.0f });
		boxPtr->SetPreferredSize(Vector2f{ 200.0f, 500.0f });
		f.root.UpdateLayout();
		EXPECT_EQ(bar.GetVisibility(), UiVisibility::Collapsed);
	}

	TEST(UiTabControlTest, SelectCloseReorderAndOverflow)
	{
		Fixture f;
		std::size_t selected{ 99 };
		std::size_t closeRequested{ 99 };
		auto tabs{ TabControl().Anchors(UiAnchorPreset::Fill)
			.Tab(u8"One", Overlay().PreferredSize(Vector2f{ 10.0f, 10.0f }))
			.Tab(u8"Two", Overlay().PreferredSize(Vector2f{ 10.0f, 10.0f }))
			.Tab(u8"Three", Overlay().PreferredSize(Vector2f{ 10.0f, 10.0f }))
			.OnSelectionChanged([&](const std::size_t index) { selected = index; })
			.Build() };
		UiTabControl* const control{ tabs.get() };
		f.Set(Overlay().Children(std::move(tabs)).Build());
		ASSERT_EQ(control->GetTabCount(), 3u);
		EXPECT_EQ(control->GetSelectedIndex(), 0u);
		UiWidget* const pageOne{ control->GetTabContent(0) };
		UiWidget* const pageTwo{ control->GetTabContent(1) };
		EXPECT_EQ(pageOne->GetParent()->GetVisibility(), UiVisibility::SelfHitTestInvisible);
		EXPECT_EQ(pageTwo->GetParent()->GetVisibility(), UiVisibility::Collapsed);
		EXPECT_FLOAT_EQ(pageOne->GetArrangedRect().Top(), 28.0f);	// 見出し帯の下

		// 見出しクリックで選択。
		const UiRect twoRect{ control->GetTabHeader(1)->GetArrangedRect() };
		f.Click(Vector2f{ twoRect.Left() + 10.0f, twoRect.Center().GetY() });
		EXPECT_EQ(control->GetSelectedIndex(), 1u);
		EXPECT_EQ(selected, 1u);
		f.root.UpdateLayout();
		EXPECT_EQ(pageTwo->GetParent()->GetVisibility(), UiVisibility::SelfHitTestInvisible);

		// ドラッグで並べ替え: "Two" を "One" の左へ。
		const UiRect oneRect{ control->GetTabHeader(0)->GetArrangedRect() };
		f.Down(Vector2f{ twoRect.Left() + 10.0f, twoRect.Center().GetY() });
		f.Move(Vector2f{ oneRect.Left() + 5.0f, twoRect.Center().GetY() });
		f.Up(Vector2f{ oneRect.Left() + 5.0f, twoRect.Center().GetY() });
		EXPECT_TRUE(control->GetTabHeader(0)->GetTitle().Equals(u8"Two"));
		EXPECT_EQ(control->GetSelectedIndex(), 0u);	// 選択はページに追従
		EXPECT_EQ(control->GetTabContent(0), pageTwo);
		f.root.UpdateLayout();

		// 閉じる: 既定は RemoveTab。コールバック束縛時は要求のみ。
		const UiRect close{ control->GetTabHeader(2)->GetCloseRect() };
		f.Click(close.Center());
		EXPECT_EQ(control->GetTabCount(), 2u);
		f.root.UpdateLayout();
		control->SetOnCloseRequested(TDelegate<void(std::size_t)>::CreateLambda([&](const std::size_t index) { closeRequested = index; }));
		f.Click(control->GetTabHeader(1)->GetCloseRect().Center());
		EXPECT_EQ(closeRequested, 1u);
		EXPECT_EQ(control->GetTabCount(), 2u);

		// Ctrl+Tab で巡回(フォーカスは見出しにある)。
		f.Dispatcher().GetFocusManager().SetFocus(control->GetTabHeader(0));
		(void)f.Dispatcher().QueueKeyEvent(UiKeyEvent{ .key = Key::Tab, .modifiers = KeyModifier::Ctrl });
		f.Dispatcher().Dispatch(kFrame);
		EXPECT_EQ(control->GetSelectedIndex(), 1u);

		// オーバーフロー: 幅 150 に 2 見出し(各 ≥60)は入るが 60px に縮めると溢れ、ボタンからメニューで選べる。
		control->SetPreferredSize(Vector2f{ 60.0f, 200.0f });
		control->SetAnchors(UiAnchorPreset::TopLeft);
		f.root.UpdateLayout();
		EXPECT_GE(control->GetStrip().GetOverflowCount(), 1u);
		f.Click(control->GetStrip().GetOverflowButtonRect().Center());
		EXPECT_EQ(f.root.GetOpenPopupCount(), 1u);
	}
}

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiGridTest, MultiLineTextBoxRowGetsFullHeightInsideScrollBox)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		auto memo{ TextBox().MultiLine().FontSize(16.0f).GridCell(1, 1).Build() };
		UiTextBox* const memoPtr{ memo.get() };
		auto grid{ Grid().Columns({ UiGridLength::Auto(), UiGridLength::Star() }).Rows({ UiGridLength::Auto() }).Children(
			Text().Content(u8"Name").GridCell(0, 0),
			TextBox().FontSize(16.0f).GridCell(0, 1),
			Text().Content(u8"Memo").GridCell(1, 0),
			std::move(memo)).Build() };
		UiGrid* const gridPtr{ grid.get() };
		root.SetContent(ScrollBox().Anchors(UiAnchorPreset::Fill).Children(VStack().Children(std::move(grid))).Build());
		root.UpdateLayout();
		EXPECT_FLOAT_EQ(memoPtr->GetArrangedRect().Height(), 16.0f * 4.0f + 10.0f);
		EXPECT_FLOAT_EQ(gridPtr->GetArrangedRect().Height(), 26.0f + 74.0f);
	}
}

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiTabControlTest, ExternalButtonSelectsTabThroughHandle)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		UiWidgetHandle tabs{};
		auto control{ TabControl().CaptureHandle(tabs)
			.Tab(u8"A", Overlay()).Tab(u8"B", Overlay()).Tab(u8"C", Overlay()).Tab(u8"D", Overlay()) };
		auto button{ Button().PreferredSize(Vector2f{ 80.0f, 30.0f }).OnClick([tabs]
		{
			if (UiTabControl* const c{ Cast<UiTabControl>(UiWidget::Resolve(tabs)) })
			{
				c->SelectTab(3);
			}
		}).Build() };
		root.SetContent(VStack().Children(std::move(button), std::move(control).PreferredSize(Vector2f{ 400.0f, 200.0f })).Build());
		root.UpdateLayout();
		UiInputDispatcher& d{ root.GetInputDispatcher() };
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = Vector2f{ 40.0f, 15.0f } });
		(void)d.QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = Vector2f{ 40.0f, 15.0f } });
		d.Dispatch(1.0f / 60.0f);
		UiTabControl* const c{ Cast<UiTabControl>(UiWidget::Resolve(tabs)) };
		ASSERT_NE(c, nullptr);
		EXPECT_EQ(c->GetSelectedIndex(), 3u);
	}
}
