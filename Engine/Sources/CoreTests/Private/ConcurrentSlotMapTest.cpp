#include <gtest/gtest.h>

#include <ZnCore/Containers/ConcurrentSlotMap.h>

#include <atomic>
#include <thread>
#include <vector>

namespace
{
	using zen::TConcurrentSlotMap;

	// 構築/破棄の釣り合い(リーク・二重破棄)をスレッド横断で検出する型。
	struct Tracked
	{
		int v{ 0 };
		static inline std::atomic<int> live{ 0 };
		explicit Tracked(int x) : v{ x } { live.fetch_add(1, std::memory_order_relaxed); }
		~Tracked() { live.fetch_sub(1, std::memory_order_relaxed); }
		Tracked(const Tracked&) = delete;
		Tracked& operator=(const Tracked&) = delete;
	};

	TEST(ConcurrentSlotMapTest, EmplaceGet)
	{
		Tracked::live = 0;
		TConcurrentSlotMap<Tracked> map;
		const auto h = map.Emplace(7);
		ASSERT_NE(map.Get(h), nullptr);
		EXPECT_EQ(map.Get(h)->v, 7);
		EXPECT_EQ(Tracked::live.load(), 1);
	}

	TEST(ConcurrentSlotMapTest, FrameCoherentFreeThenReclaim)
	{
		Tracked::live = 0;
		TConcurrentSlotMap<Tracked> map;
		const auto h = map.Emplace(1);
		map.Free(h);
		// フレーム整合: フレーム中はまだ有効。
		EXPECT_NE(map.Get(h), nullptr);
		EXPECT_EQ(Tracked::live.load(), 1);

		map.Reclaim();
		// 境界後は失効・破棄済み。
		EXPECT_EQ(map.Get(h), nullptr);
		EXPECT_EQ(Tracked::live.load(), 0);
	}

	TEST(ConcurrentSlotMapTest, RecycleBumpsGeneration)
	{
		TConcurrentSlotMap<int> map;
		const auto h1 = map.Emplace(10);
		map.Free(h1);
		map.Reclaim();
		const auto h2 = map.Emplace(20);

		EXPECT_EQ(map.Get(h1), nullptr);   // 旧ハンドルは失効
		ASSERT_NE(map.Get(h2), nullptr);
		EXPECT_EQ(*map.Get(h2), 20);
		EXPECT_NE(h1.generation, h2.generation); // スロット再利用でも generation は別
	}

	TEST(ConcurrentSlotMapTest, DoubleFreeIsSafe)
	{
		TConcurrentSlotMap<int> map;
		const auto h = map.Emplace(1);
		map.Free(h);
		map.Free(h); // 同フレーム二重解放しても Reclaim が parity で冪等に処理
		map.Reclaim();
		EXPECT_EQ(map.Get(h), nullptr);
	}

	TEST(ConcurrentSlotMapTest, ConcurrentEmplaceGetFree)
	{
		using Map = TConcurrentSlotMap<Tracked>;
		using Handle = Map::Handle;
		Tracked::live = 0;
		Map map;

		constexpr int kThreads = 8;
		constexpr int kPer = 5000;
		std::vector<std::vector<Handle>> handles(kThreads);

		// 並行 Emplace。
		{
			std::vector<std::thread> threads;
			for (int t = 0; t < kThreads; ++t)
			{
				threads.emplace_back([&, t] {
					for (int i = 0; i < kPer; ++i) { handles[t].push_back(map.Emplace(t * kPer + i)); }
				});
			}
			for (auto& th : threads) { th.join(); }
		}
		EXPECT_EQ(Tracked::live.load(), kThreads * kPer);

		// 全ハンドルが正しい値で引ける(ロックフリー Get)。
		for (int t = 0; t < kThreads; ++t)
		{
			for (int i = 0; i < kPer; ++i)
			{
				Tracked* const p{ map.Get(handles[t][i]) };
				ASSERT_NE(p, nullptr);
				EXPECT_EQ(p->v, t * kPer + i);
			}
		}

		// 並行 Free(各スレッドは自分の分のみ=重複なし)。
		{
			std::vector<std::thread> threads;
			for (int t = 0; t < kThreads; ++t)
			{
				threads.emplace_back([&, t] {
					for (const Handle h : handles[t]) { map.Free(h); }
				});
			}
			for (auto& th : threads) { th.join(); }
		}

		map.Reclaim();
		EXPECT_EQ(Tracked::live.load(), 0);
		for (int t = 0; t < kThreads; ++t)
		{
			for (const Handle h : handles[t]) { EXPECT_EQ(map.Get(h), nullptr); }
		}
	}

	TEST(ConcurrentSlotMapTest, MultiFrameStressRecyclesMemory)
	{
		using Map = TConcurrentSlotMap<Tracked>;
		using Handle = Map::Handle;
		Tracked::live = 0;
		Map map;

		constexpr int kThreads = 4;
		constexpr int kPer = 2000;
		constexpr int kFrames = 12;

		for (int frame = 0; frame < kFrames; ++frame)
		{
			std::vector<std::vector<Handle>> handles(kThreads);
			{
				std::vector<std::thread> threads;
				for (int t = 0; t < kThreads; ++t)
				{
					threads.emplace_back([&, t] {
						for (int i = 0; i < kPer; ++i) { handles[t].push_back(map.Emplace(i)); }
					});
				}
				for (auto& th : threads) { th.join(); }
			}
			{
				std::vector<std::thread> threads;
				for (int t = 0; t < kThreads; ++t)
				{
					threads.emplace_back([&, t] {
						for (const Handle h : handles[t]) { map.Free(h); }
					});
				}
				for (auto& th : threads) { th.join(); }
			}
			map.Reclaim();
			EXPECT_EQ(Tracked::live.load(), 0);
		}
	}
}
