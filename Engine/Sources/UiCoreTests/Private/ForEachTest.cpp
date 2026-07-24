#include <ZnUiCore/Widgets/UiForEach.h>
#include <ZnUiCore/Signals/UiState.h>
#include <ZnCore/Containers/Array.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/UiRoot.h>
#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	std::unique_ptr<UiForEach> BuildIntList(UiState<TArray<int>>& items)
	{
		return ForEach(
			items,
			[](const int value) { return static_cast<uint64_t>(value); },
			[](const int& value)
			{
				return Image().PreferredSize(Vector2f{ 10.0f, static_cast<float>(value) });
			}).Build();
	}

	TEST(UiForEachTest, BuildsChildrenOnMount)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 100.0f, 300.0f });
		UiState<TArray<int>> items{ TArray<int>{ 1, 2, 3 } };

		auto forEach{ BuildIntList(items) };
		UiForEach* const panel{ forEach.get() };
		root.SetContent(std::move(forEach));

		ASSERT_EQ(panel->GetChildren().size(), 3u);
		root.UpdateLayout();
		EXPECT_EQ(panel->GetChildren()[1]->GetArrangedRect(), (UiRect{ 0.0f, 1.0f, 10.0f, 2.0f }));
	}

	TEST(UiForEachTest, KeyedReuseKeepsIdentityAcrossReorder)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 100.0f, 300.0f });
		UiState<TArray<int>> items{ TArray<int>{ 1, 2, 3 } };

		auto forEach{ BuildIntList(items) };
		UiForEach* const panel{ forEach.get() };
		root.SetContent(std::move(forEach));

		const auto children{ panel->GetChildren() };
		UiWidget* const w1{ children[0].get() };
		UiWidget* const w3{ children[2].get() };

		// 並べ替え+削除: 同一 key の子はポインタ不変(identity 維持)、削除分は消える。
		items.SetAlways(TArray<int>{ 3, 1 });
		root.GetScheduler().Flush();

		const auto reordered{ panel->GetChildren() };
		ASSERT_EQ(reordered.size(), 2u);
		EXPECT_EQ(reordered[0].get(), w3);
		EXPECT_EQ(reordered[1].get(), w1);
		EXPECT_TRUE(reordered[0]->IsMounted());

		// 追加: 新 key だけ新規構築される。
		items.SetAlways(TArray<int>{ 3, 1, 7 });
		root.GetScheduler().Flush();
		const auto grown{ panel->GetChildren() };
		ASSERT_EQ(grown.size(), 3u);
		EXPECT_EQ(grown[0].get(), w3);
		EXPECT_EQ(grown[1].get(), w1);
		// 新 key の子は buildFn から新規構築されている(高さ=値7)。
		EXPECT_EQ(grown[2]->GetPreferredSize(), (Vector2f{ 10.0f, 7.0f }));
		EXPECT_TRUE(grown[2]->IsMounted());
	}

	TEST(UiForEachTest, ThousandItemStress)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 400.0f, 4000.0f });

		TArray<int> source;
		source.Reserve(1000);
		for (int i{ 0 }; i < 1000; ++i)
		{
			source.Add(i);
		}
		UiState<TArray<int>> items{ std::move(source) };

		auto forEach{ BuildIntList(items) };
		UiForEach* const panel{ forEach.get() };
		root.SetContent(std::move(forEach));
		root.UpdateLayout();
		ASSERT_EQ(panel->GetChildren().size(), 1000u);
		UiWidget* const lastWidget{ panel->GetChildren()[999].get() };

		// 逆順: 全 key 再利用(identity 維持)で並びだけ変わる。
		TArray<int> reversed;
		reversed.Reserve(1000);
		for (int i{ 999 }; i >= 0; --i)
		{
			reversed.Add(i);
		}
		items.SetAlways(std::move(reversed));
		root.GetScheduler().Flush();
		root.UpdateLayout();
		ASSERT_EQ(panel->GetChildren().size(), 1000u);
		EXPECT_EQ(panel->GetChildren()[0].get(), lastWidget);

		// 偶数だけ残す: 500 個へ縮む。
		TArray<int> evens;
		evens.Reserve(500);
		for (int i{ 0 }; i < 1000; i += 2)
		{
			evens.Add(i);
		}
		items.SetAlways(std::move(evens));
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_EQ(panel->GetChildren().size(), 500u);
	}

	TEST(UiForEachTest, RemovedItemBindingsDisconnect)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 100.0f, 300.0f });
		UiState<TArray<int>> items{ TArray<int>{ 1, 2 } };
		UiState<int> shared{ 0 };
		int effectRuns{ 0 };

		// 各項目が shared を読む per-item binding を持つ。
		root.SetContent(ForEach(
			items,
			[](const int value) { return static_cast<uint64_t>(value); },
			[&](const int& /*value*/)
			{
				return Text().BindText([&]
				{
					++effectRuns;
					return shared.Get() > 0 ? u8"on" : u8"off";
				});
			}).Build());
		EXPECT_EQ(effectRuns, 2);	// 2項目ぶん即時実行

		// 1項目削除後、shared の変更で走る effect は残った1つだけ(per-item スコープごと解除)。
		items.SetAlways(TArray<int>{ 1 });
		root.GetScheduler().Flush();
		effectRuns = 0;
		shared.Set(1);
		root.GetScheduler().Flush();
		EXPECT_EQ(effectRuns, 1);
	}
}
