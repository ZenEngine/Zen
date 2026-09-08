#include <ZnRhi/RetireQueue.h>
#include <gtest/gtest.h>
#include <cstdint>
#include <vector>

// RetireQueue(バックエンド非依存の回収リング)の純 CPU テスト。デバイス不要。
namespace zen::test
{
	namespace
	{
		struct Item final
		{
			rhi::RetireFences fences{};
			int value{ -1 };
		};

		[[nodiscard]] rhi::RetireFences Fences(uint64_t graphics, uint64_t compute = 0, uint64_t copy = 0)
		{
			rhi::RetireFences f{};
			f.values[0] = graphics;
			f.values[1] = compute;
			f.values[2] = copy;
			return f;
		}
	}

	// 先頭から「完了済み」だけが順に取り出され、未達で止まる。
	TEST(RhiRetireQueue, DrainsOnlyRetiredItemsInOrder)
	{
		rhi::TRetireQueue<Item> queue;
		for (int i{ 0 }; i < 10; ++i)
		{
			queue.Push(Item{ .fences = Fences(static_cast<uint64_t>(i)), .value = i });
		}
		std::vector<int> drained;
		queue.Drain([](const rhi::RetireFences& f) { return f.values[0] <= 4; },
			[&](Item&& item) { drained.push_back(item.value); });
		ASSERT_EQ(drained.size(), 5u);
		for (int i{ 0 }; i < 5; ++i)
		{
			EXPECT_EQ(drained[static_cast<size_t>(i)], i);
		}
		EXPECT_EQ(queue.Count(), 5u);
	}

	// 折り返し中の成長で順序が保たれる(初期容量 64 を超えて、先頭が中間位置にある状態で伸ばす)。
	TEST(RhiRetireQueue, GrowthPreservesOrderAcrossWrap)
	{
		rhi::TRetireQueue<Item> queue;
		uint64_t fence{ 0 };
		for (int i{ 0 }; i < 60; ++i)
		{
			queue.Push(Item{ .fences = Fences(fence++), .value = i });
		}
		// 先頭 40 件を取り出して first を進める。
		int expected{ 0 };
		queue.Drain([](const rhi::RetireFences& f) { return f.values[0] < 40; },
			[&](Item&& item) { EXPECT_EQ(item.value, expected++); });
		// 折り返しつつ容量超えまで積む。
		for (int i{ 60 }; i < 200; ++i)
		{
			queue.Push(Item{ .fences = Fences(fence++), .value = i });
		}
		queue.Drain([](const rhi::RetireFences&) { return true; },
			[&](Item&& item) { EXPECT_EQ(item.value, expected++); });
		EXPECT_EQ(expected, 200);
		EXPECT_TRUE(queue.Empty());
	}

	// 複数キューの条件は全キューが達して初めて完了(1 本でも未達なら止まる)。
	TEST(RhiRetireQueue, AllQueuesMustReach)
	{
		rhi::TRetireQueue<Item> queue;
		queue.Push(Item{ .fences = Fences(1, 5), .value = 0 });
		int drained{ 0 };
		const rhi::RetireFences completed{ Fences(10, 4) }; // compute が未達
		queue.Drain([&](const rhi::RetireFences& f) { return completed.IsNotBefore(f); },
			[&](Item&&) { ++drained; });
		EXPECT_EQ(drained, 0);
		const rhi::RetireFences later{ Fences(10, 5) };
		queue.Drain([&](const rhi::RetireFences& f) { return later.IsNotBefore(f); },
			[&](Item&&) { ++drained; });
		EXPECT_EQ(drained, 1);
	}

	// コールバックキュー: 空コールバックは無視、Drain 中の再入 Push でも安全。
	TEST(RhiRetireQueue, CallbackQueueReentrantPush)
	{
		rhi::RetireCallbackQueue callbacks;
		callbacks.Push(Fences(1), rhi::GpuRetireCallback{});
		EXPECT_TRUE(callbacks.Empty());

		int calls{ 0 };
		int* const counter{ &calls };
		rhi::RetireCallbackQueue* const self{ &callbacks };
		for (int i{ 0 }; i < 100; ++i)
		{
			callbacks.Push(Fences(static_cast<uint64_t>(i)), [counter, self, i]
				{
					++*counter;
					if (i == 0)
					{
						// 再入: リングが伸びる可能性があるが、取り出し済みの項目なので安全。
						self->Push(Fences(1000), [counter] { ++*counter; });
					}
				});
		}
		callbacks.Drain([](const rhi::RetireFences& f) { return f.values[0] < 1000; });
		EXPECT_EQ(calls, 100);
		EXPECT_EQ(callbacks.Count(), 1u);
		callbacks.Drain([](const rhi::RetireFences&) { return true; });
		EXPECT_EQ(calls, 101);
	}
}
