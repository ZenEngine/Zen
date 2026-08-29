#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Model/UiSelectionModel.h>
#include <ZnUiCore/UiRoot.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	[[nodiscard]] String FormatInt(const int value)
	{
		char buffer[32]{};
		std::snprintf(buffer, sizeof(buffer), "item%d", value);
		return String{ AsUtf8(buffer) };
	}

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
		void Click(const Vector2f p, const KeyModifier modifiers = KeyModifier::None)
		{
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Down, .position = p, .button = MouseButton::Left, .modifiers = modifiers });
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Up, .position = p, .button = MouseButton::Left, .modifiers = modifiers });
			Dispatcher().Dispatch(kFrame);
			root.UpdateLayout();
		}
		void Key(const zen::Key key, const KeyModifier modifiers = KeyModifier::None)
		{
			(void)Dispatcher().QueueKeyEvent(UiKeyEvent{ .key = key, .modifiers = modifiers });
			Dispatcher().Dispatch(kFrame);
			root.UpdateLayout();
		}
		void Wheel(const Vector2f p, const float notches)
		{
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ .type = UiPointerEventType::Wheel, .position = p, .wheelDelta = Vector2f{ 0.0f, notches } });
			Dispatcher().Dispatch(kFrame);
			root.UpdateLayout();
		}
	};

	TEST(UiSelectionModelTest, SingleMultiRangeAndShift)
	{
		UiSelectionModel model;
		int changed{ 0 };
		model.SetOnChanged(TDelegate<void()>::CreateLambda([&] { ++changed; }));
		model.SetItemCount(10);
		model.SetMode(UiSelectionMode::Multi);
		model.Click(2, false, false);
		model.Click(5, false, true);	// Shift: 2..5
		EXPECT_EQ(model.GetSelectedCount(), 4u);
		EXPECT_TRUE(model.IsSelected(3));
		EXPECT_EQ(model.GetAnchor(), 2u);
		EXPECT_EQ(model.GetCurrent(), 5u);
		model.Click(7, true, false);	// Ctrl: 追加
		EXPECT_TRUE(model.IsSelected(7));
		EXPECT_EQ(model.GetSelectedCount(), 5u);
		model.Click(3, true, false);	// Ctrl: 解除
		EXPECT_FALSE(model.IsSelected(3));
		EXPECT_EQ(changed, 4);

		model.OnItemsRemoved(0, 2);		// 先頭 2 つ削除 → 2..5 は 0..3、7 は 5
		EXPECT_TRUE(model.IsSelected(0));
		EXPECT_TRUE(model.IsSelected(5));
		EXPECT_FALSE(model.IsSelected(7));
		EXPECT_EQ(model.GetItemCount(), 8u);
		model.OnItemsInserted(0, 1);
		EXPECT_TRUE(model.IsSelected(1));
		EXPECT_TRUE(model.IsSelected(6));

		model.SetMode(UiSelectionMode::Single);	// 1 つだけ残る
		EXPECT_EQ(model.GetSelectedCount(), 1u);
		model.Click(4, false, true);	// Single では Shift も単一
		EXPECT_EQ(model.GetSelectedCount(), 1u);
		EXPECT_TRUE(model.IsSelected(4));
		model.SetItemCount(3);			// 範囲外は落ちる
		EXPECT_EQ(model.GetSelectedCount(), 0u);
	}

	TEST(UiListViewTest, VirtualizesRowsScrollsAndSelects)
	{
		Fixture f;
		int built{ 0 };
		std::size_t activated{ 99 };
		auto list{ ListView().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 200.0f, 100.0f })
			.ItemCount(1000).RowHeight(20.0f).SelectionMode(UiSelectionMode::Multi)
			.RowFactory([&](const std::size_t index) { ++built; return Text().Content(index % 2 == 0 ? u8"even" : u8"odd"); })
			.OnActivated([&](const std::size_t index) { activated = index; })
			.Build() };
		UiListView* const listPtr{ list.get() };
		f.Set(Overlay().Children(std::move(list)).Build());
		// 100px / 20px = 5 行 + 1 の余裕だけ生成(1000 行は作らない)。
		EXPECT_EQ(listPtr->GetMountedRowCount(), 6u);
		EXPECT_EQ(built, 6);
		EXPECT_NE(listPtr->FindRow(0), nullptr);
		EXPECT_EQ(listPtr->FindRow(6), nullptr);
		EXPECT_FLOAT_EQ(listPtr->GetMaxScrollOffset(), 1000.0f * 20.0f - 100.0f);

		// ホイール 1 ノッチ = 3 行。
		f.Wheel(Vector2f{ 100.0f, 50.0f }, -1.0f);
		EXPECT_FLOAT_EQ(listPtr->GetScrollOffset(), 60.0f);
		EXPECT_EQ(listPtr->GetFirstVisibleIndex(), 3u);
		EXPECT_EQ(listPtr->FindRow(0), nullptr);
		EXPECT_NE(listPtr->FindRow(3), nullptr);
		EXPECT_FLOAT_EQ(listPtr->FindRow(3)->GetArrangedRect().Top(), 0.0f);
		EXPECT_EQ(built, 9);	// 3 行だけ新規

		// クリック選択 → Shift クリックで範囲 → Ctrl クリックでトグル。
		f.Click(Vector2f{ 50.0f, 10.0f });	// 行 3
		EXPECT_TRUE(listPtr->GetSelection().IsSelected(3));
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), listPtr);
		f.Click(Vector2f{ 50.0f, 50.0f }, KeyModifier::Shift);	// 行 5
		EXPECT_EQ(listPtr->GetSelection().GetSelectedCount(), 3u);
		f.Click(Vector2f{ 50.0f, 30.0f }, KeyModifier::Ctrl);	// 行 4 解除
		EXPECT_FALSE(listPtr->GetSelection().IsSelected(4));

		// ダブルクリックで OnActivated。
		f.root.TickAnimations(1.0f);
		f.Click(Vector2f{ 50.0f, 10.0f });
		f.root.TickAnimations(0.1f);
		f.Click(Vector2f{ 50.0f, 10.0f });
		EXPECT_EQ(activated, 3u);

		// キーボード: End で末尾へ(可視範囲が追従)、Enter で activate、Ctrl+A。
		f.Key(Key::End);
		EXPECT_EQ(listPtr->GetSelection().GetCurrent(), 999u);
		EXPECT_NE(listPtr->FindRow(999), nullptr);
		EXPECT_FLOAT_EQ(listPtr->GetScrollOffset(), listPtr->GetMaxScrollOffset());
		f.Key(Key::Enter);
		EXPECT_EQ(activated, 999u);
		f.Key(Key::A, KeyModifier::Ctrl);
		EXPECT_EQ(listPtr->GetSelection().GetSelectedCount(), 1000u);
		f.Key(Key::Home);
		EXPECT_EQ(listPtr->GetSelection().GetSelectedCount(), 1u);
		EXPECT_EQ(listPtr->GetFirstVisibleIndex(), 0u);

		// 内容変更: 行数を減らすと選択もクランプ。
		listPtr->SetItemCount(2);
		f.root.UpdateLayout();
		EXPECT_EQ(listPtr->GetMountedRowCount(), 2u);
		EXPECT_FLOAT_EQ(listPtr->GetScrollOffset(), 0.0f);
	}

	/** テスト用ツリー: id = 親*10 + 子番号+1(1..3 がルート直下、11..13 が 1 の子…深さ 3)。 */
	struct TestTree final
	{
		static std::size_t ChildCount(const UiTreeNodeId node)
		{
			if (node == kUiTreeRoot) { return 3; }
			return node < 100 ? 3 : 0;	// 深さ 2 まで子あり
		}
		static UiTreeNodeId Child(const UiTreeNodeId node, const std::size_t index)
		{
			return node * 10 + index + 1;
		}
	};

	TEST(UiTreeViewTest, FlattensExpandsAndNavigates)
	{
		Fixture f;
		auto tree{ TreeView().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 300.0f, 200.0f }).RowHeight(20.0f)
			.Adapter(&TestTree::ChildCount, &TestTree::Child, [](const UiTreeNodeId node) { return Text().Content(node % 2 == 0 ? u8"e" : u8"o"); })
			.Build() };
		UiTreeView* const treePtr{ tree.get() };
		f.Set(Overlay().Children(std::move(tree)).Build());
		EXPECT_EQ(treePtr->GetItemCount(), 3u);	// ルート直下だけ
		EXPECT_EQ(treePtr->GetNodeAt(1), 2u);

		treePtr->SetExpanded(2, true);
		f.root.UpdateLayout();
		EXPECT_EQ(treePtr->GetItemCount(), 6u);	// 1, 2, 21, 22, 23, 3
		EXPECT_EQ(treePtr->GetNodeAt(2), 21u);
		EXPECT_EQ(treePtr->GetDepthAt(2), 1u);
		EXPECT_EQ(treePtr->GetParentRow(2), 1u);
		// 展開した行の中身はインデント+矢印+ラベル。
		const UiListRow* const row{ treePtr->FindRow(2) };
		ASSERT_NE(row, nullptr);
		const UiWidget* const line{ row->GetChildren()[0].get() };
		ASSERT_EQ(line->GetChildren().size(), 3u);
		EXPECT_FLOAT_EQ(line->GetChildren()[0]->GetArrangedRect().Width(), 16.0f + 4.0f);	// depth 1

		// 矢印クリックで折りたたみ(選択は動かない)。
		const UiRect arrow{ treePtr->FindRow(1)->GetChildren()[0]->GetChildren()[1]->GetArrangedRect() };
		f.Click(arrow.Center());
		EXPECT_EQ(treePtr->GetItemCount(), 3u);
		EXPECT_EQ(treePtr->GetSelection().GetSelectedCount(), 0u);

		// キーボード: 行 1 を選択 → → で展開 → → で最初の子 → ← で親 → ← で折りたたみ。
		f.Click(Vector2f{ 150.0f, 30.0f });
		EXPECT_TRUE(treePtr->GetSelection().IsSelected(1));
		f.Key(Key::RightArrow);
		EXPECT_TRUE(treePtr->IsExpanded(2));
		EXPECT_TRUE(treePtr->GetSelection().IsSelected(1));	// 選択はノードで保たれる
		f.Key(Key::RightArrow);
		EXPECT_EQ(treePtr->GetNodeAt(treePtr->GetSelection().GetCurrent()), 21u);
		f.Key(Key::LeftArrow);
		EXPECT_EQ(treePtr->GetNodeAt(treePtr->GetSelection().GetCurrent()), 2u);
		f.Key(Key::LeftArrow);
		EXPECT_FALSE(treePtr->IsExpanded(2));
		EXPECT_EQ(treePtr->GetItemCount(), 3u);

		treePtr->ExpandAll();
		f.root.UpdateLayout();
		EXPECT_EQ(treePtr->GetItemCount(), 3u + 9u + 27u);
		EXPECT_EQ(treePtr->FindRowOf(123), 8u);		// 深さ優先: 1, 11, 111, 112, 113, 12, 121, 122, 123
		EXPECT_EQ(treePtr->FindRowOf(333), 3u + 9u + 27u - 1u);
	}

	TEST(UiComboBoxTest, OpensListSelectsAndFilters)
	{
		Fixture f;
		std::size_t changed{ 99 };
		TArray<String> names;
		TArray<StringView> views;
		for (int i{ 0 }; i < 12; ++i)
		{
			names.Add(FormatInt(i));
		}
		for (const String& name : names)
		{
			views.Add(name.ToView());
		}
		auto combo{ ComboBox().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 160.0f, 30.0f })
			.Items(Span<const StringView>{ views.GetData(), views.Num() }).Selected(1)
			.OnSelectionChanged([&](const std::size_t index) { changed = index; })
			.Build() };
		UiComboBox* const comboPtr{ combo.get() };
		f.Set(Overlay().Children(std::move(combo)).Build());
		EXPECT_TRUE(comboPtr->GetSelectedText().Equals(u8"item1"));

		// 閉じたまま ↓ で選択が動く(通知あり)。
		f.Dispatcher().GetFocusManager().SetFocus(comboPtr);
		f.Key(Key::DownArrow);
		EXPECT_EQ(comboPtr->GetSelectedIndex(), 2u);
		EXPECT_EQ(changed, 2u);

		// クリックで開く: 12 項目 ≥ 10 なので検索欄付き。8 行表示。
		f.Click(Vector2f{ 80.0f, 15.0f });
		EXPECT_TRUE(comboPtr->IsOpen());
		EXPECT_EQ(f.root.GetOpenPopupCount(), 1u);
		UiWidget* const focused{ f.Dispatcher().GetFocusManager().GetFocused() };
		ASSERT_NE(focused, nullptr);
		EXPECT_TRUE(focused->WantsTextInput());	// 検索欄
		// "1" で絞り込み → item1, item10, item11 の 3 件。
		(void)f.Dispatcher().QueueTextInput('1');
		f.Dispatcher().Dispatch(kFrame);
		f.root.UpdateLayout();
		UiListView* list{ nullptr };
		{
			// ポップアップ → 枠 → 縦積み → [検索, リスト]
			const UiWidget* const frame{ f.root.GetPopupContent(f.root.FindPopupOf(*focused)) };
			ASSERT_NE(frame, nullptr);
			const UiWidget* const column{ frame->GetChildren()[0].get() };
			list = static_cast<UiListView*>(column->GetChildren()[1].get());
		}
		EXPECT_EQ(list->GetItemCount(), 3u);
		// リストの 2 行目(item10)をクリック → 選択・閉じる。
		const UiRect row{ list->FindRow(1)->GetArrangedRect() };
		f.Click(row.Center());
		EXPECT_FALSE(comboPtr->IsOpen());
		EXPECT_EQ(comboPtr->GetSelectedIndex(), 10u);
		EXPECT_EQ(changed, 10u);
		EXPECT_EQ(f.Dispatcher().GetFocusManager().GetFocused(), comboPtr);	// フォーカス復帰
		f.root.UpdateLayout();
		EXPECT_EQ(f.root.GetOpenPopupCount(), 0u);

		// 外側クリックで閉じる。
		f.Click(Vector2f{ 80.0f, 15.0f });
		EXPECT_TRUE(comboPtr->IsOpen());
		f.Click(Vector2f{ 390.0f, 290.0f });
		EXPECT_FALSE(comboPtr->IsOpen());
	}
}
