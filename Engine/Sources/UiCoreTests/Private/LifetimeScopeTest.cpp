#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiLifetimeScopeTest, TokenDiesFirstThenDeferredLifoThenPopups)
	{
		UiRoot root;
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		root.SetContent(Overlay().Build());
		root.UpdateLayout();
		UiLifetimeScope scope;
		const UiLifetimeToken token{ scope.GetToken() };
		EXPECT_TRUE(token.IsAlive());

		TArray<int> order;
		bool tokenAliveDuringCleanup{ true };
		scope.Defer(TDelegate<void()>::CreateLambda([&] { order.Add(1); tokenAliveDuringCleanup = token.IsAlive(); }));
		scope.Defer(TDelegate<void()>::CreateLambda([&] { order.Add(2); }));
		UiPopupOptions options{};
		options.modal = false;
		const UiPopupId popup{ root.OpenPopup(Overlay().PreferredSize(Vector2f{ 10.0f, 10.0f }).Build(), options) };
		scope.OwnPopup(root, popup);
		EXPECT_TRUE(root.IsPopupOpen(popup));

		scope.Reset();
		EXPECT_FALSE(token.IsAlive());			// 1. トークン無効化が最初
		EXPECT_FALSE(tokenAliveDuringCleanup);	//   (後始末の実行時点で既に無効)
		ASSERT_EQ(order.Num(), 2u);
		EXPECT_EQ(order[0], 2);					// 2. LIFO
		EXPECT_EQ(order[1], 1);
		EXPECT_FALSE(root.IsPopupOpen(popup));	// 3. 所有ポップアップが閉じる
		EXPECT_TRUE(scope.IsAlive());			// 再利用可能(新トークン)
		EXPECT_FALSE(token.IsAlive());			// 古いトークンは無効のまま

		// guard: 死んだトークンでは呼ばれない。
		int calls{ 0 };
		auto guarded{ UiGuard(token, [&] { ++calls; }) };
		guarded();
		EXPECT_EQ(calls, 0);
		auto live{ UiGuard(scope.GetToken(), [&] { ++calls; }) };
		live();
		EXPECT_EQ(calls, 1);
	}

	TEST(UiLifetimeScopeTest, DialogOwnedByLayerClosesWithLayerAndCallbackIsGuarded)
	{
		FakeFontProvider font;
		UiRoot root;
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		root.SetLayer(UiRoot::kGameLayer, Overlay().Build());
		root.UpdateLayout();
		int callbacks{ 0 };
		UiDialogDesc desc{};
		desc.title = u8"t";
		const UiPopupId id{ UiOpenDialog(root, desc, TDelegate<void(std::size_t)>::CreateLambda([&](std::size_t) { ++callbacks; }),
			&root.GetLayerScope(UiRoot::kGameLayer)) };
		root.UpdateLayout();
		EXPECT_TRUE(root.IsPopupOpen(id));
		EXPECT_EQ(root.GetInputDispatcher().GetTopModal(), root.GetPopupContent(id));
		// レイヤー差し替え = 所有者破棄 → ダイアログも閉じ、コールバックは呼ばれない。
		root.BeginFrame();
		root.SetLayer(UiRoot::kGameLayer, nullptr);
		EXPECT_FALSE(root.IsPopupOpen(id));
		EXPECT_EQ(root.GetInputDispatcher().GetTopModal(), nullptr);
		EXPECT_EQ(callbacks, 0);
		root.UpdateLayout();
		EXPECT_EQ(root.GetOpenPopupCount(), 0u);
	}

	TEST(UiLifetimeScopeTest, WidgetKnowsItsMountScopeAndTokenDiesOnUnmount)
	{
		UiRoot root;
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		UiState<bool> shown{ true };
		auto inner{ Button().PreferredSize(Vector2f{ 10.0f, 10.0f }).Build() };
		UiButton* const innerPtr{ inner.get() };
		root.SetContent(Overlay().Children(Show([&] { return shown.Get(); }).Children(std::move(inner))).Build());
		root.GetScheduler().Flush();
		root.UpdateLayout();
		ASSERT_NE(innerPtr->GetMountScope(), nullptr);
		EXPECT_NE(innerPtr->GetMountScope(), &root.GetLayerScope(UiRoot::kSceneLayer));	// UiShow の境界
		const UiLifetimeToken token{ innerPtr->GetLifetimeToken() };
		EXPECT_TRUE(token.IsAlive());
		shown.Set(false);
		root.GetScheduler().Flush();
		EXPECT_FALSE(innerPtr->IsMounted());
		EXPECT_FALSE(token.IsAlive());	// 非表示(境界の Reset)で無効化
		shown.Set(true);
		root.GetScheduler().Flush();
		EXPECT_TRUE(innerPtr->IsMounted());
		EXPECT_TRUE(innerPtr->GetLifetimeToken().IsAlive());	// 再表示で新トークン
	}

	TEST(UiForEachTest, ReorderKeepsIdentityAndReleasesRemovedScopes)
	{
		UiRoot root;
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
		UiState<TArray<int>> items{ TArray<int>{} };
		{
			TArray<int> initial;
			for (int i{ 0 }; i < 50; ++i)
			{
				initial.Add(i);
			}
			items.Set(std::move(initial));
		}
		int built{ 0 };
		auto list{ ForEach(items, [](const int v) { return static_cast<uint64_t>(v); },
			[&](const int v) { ++built; return Button().PreferredSize(Vector2f{ 10.0f, 10.0f }).SemanticName(v % 2 == 0 ? u8"even" : u8"odd"); }).Build() };
		UiForEach* const listPtr{ list.get() };
		root.SetContent(std::move(list));
		root.GetScheduler().Flush();
		root.UpdateLayout();
		ASSERT_EQ(listPtr->GetChildren().size(), 50u);
		EXPECT_EQ(built, 50);
		const UiWidget* const w7{ listPtr->GetChildren()[7].get() };
		const UiWidget* const w42{ listPtr->GetChildren()[42].get() };
		const UiLifetimeToken token7{ w7->GetLifetimeToken() };

		// 逆順 + 一部削除: 生き残った key はポインタが同じ、削除された key のトークンは死ぬ。
		{
			TArray<int> reversed;
			for (int i{ 49 }; i >= 0; --i)
			{
				if (i != 42)
				{
					reversed.Add(i);
				}
			}
			const UiLifetimeToken token42{ w42->GetLifetimeToken() };
			items.Set(std::move(reversed));
			root.GetScheduler().Flush();
			EXPECT_FALSE(token42.IsAlive());
		}
		ASSERT_EQ(listPtr->GetChildren().size(), 49u);
		EXPECT_EQ(built, 50);	// 再構築なし
		EXPECT_EQ(listPtr->GetChildren()[49 - 1 - 7].get(), w7);	// 7 は逆順で index 41
		EXPECT_TRUE(token7.IsAlive());
		// 追加: 新 key だけ build。
		{
			TArray<int> added;
			for (int i{ 0 }; i < 49; ++i)
			{
				added.Add(i == 42 ? 100 : i);
			}
			items.Set(std::move(added));
			root.GetScheduler().Flush();
		}
		EXPECT_EQ(built, 51);
	}
}
