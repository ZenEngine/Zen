#include <ZnCore/BuildConfig.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Tasks/TaskSystem.h>

#include <atomic>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

#include <memory>
#include <vector>

namespace
{
	using zen::TickFunction;
	using zen::TickGroup;
	using zen::TickInfo;
	using zen::TickScheduler;

	TickInfo MakeInfo(float dt = 0.016f, uint64_t frame = 1)
	{
		return TickInfo{ .deltaSeconds = dt, .frameNumber = frame };
	}

	TEST(TickSchedulerTest, ExecutesInPriorityThenRegistrationOrder)
	{
		TickScheduler scheduler{};
		std::vector<int> order{};

		TickFunction late{};
		late.BindLambda([&](const TickInfo&) { order.push_back(3); });
		late.SetGroup(TickGroup::Update);
		late.SetPriority(5);
		scheduler.Register(late);

		TickFunction first{};
		first.BindLambda([&](const TickInfo&) { order.push_back(1); });
		first.SetGroup(TickGroup::Update);
		scheduler.Register(first); // priority 0

		TickFunction second{};
		second.BindLambda([&](const TickInfo&) { order.push_back(2); });
		second.SetGroup(TickGroup::Update);
		scheduler.Register(second); // priority 0・first より後に登録

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(order, (std::vector<int>{ 1, 2, 3 })); // priority 昇順・同値は登録順
	}

	TEST(TickSchedulerTest, ReRegisterGetsNewRegistrationOrder)
	{
		TickScheduler scheduler{};
		std::vector<int> order{};

		TickFunction a{};
		a.BindLambda([&](const TickInfo&) { order.push_back(1); });
		a.SetGroup(TickGroup::Update);
		scheduler.Register(a);

		TickFunction b{};
		b.BindLambda([&](const TickInfo&) { order.push_back(2); });
		b.SetGroup(TickGroup::Update);
		scheduler.Register(b);

		// a を解除→再登録すると新しい順序番号(末尾側)になる。
		scheduler.Unregister(a);
		scheduler.Register(a);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(order, (std::vector<int>{ 2, 1 }));
	}

	TEST(TickSchedulerTest, GroupsAreIndependent)
	{
		TickScheduler scheduler{};
		int frameBegin{ 0 };
		int preRender{ 0 };

		TickFunction fb{};
		fb.BindLambda([&](const TickInfo&) { ++frameBegin; });
		fb.SetGroup(TickGroup::FrameBegin);
		scheduler.Register(fb);

		TickFunction pr{};
		pr.BindLambda([&](const TickInfo&) { ++preRender; });
		pr.SetGroup(TickGroup::PreRender);
		scheduler.Register(pr);

		scheduler.Tick(TickGroup::FrameBegin, MakeInfo());
		EXPECT_EQ(frameBegin, 1);
		EXPECT_EQ(preRender, 0);

		scheduler.Tick(TickGroup::PreRender, MakeInfo());
		EXPECT_EQ(preRender, 1);
	}

	TEST(TickSchedulerTest, SetEnabledSkipsExecution)
	{
		TickScheduler scheduler{};
		int calls{ 0 };

		TickFunction fn{};
		fn.BindLambda([&](const TickInfo&) { ++calls; });
		fn.SetGroup(TickGroup::Update);
		scheduler.Register(fn);

		fn.SetEnabled(false);
		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(calls, 0);

		fn.SetEnabled(true);
		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(calls, 1);
	}

	TEST(TickSchedulerTest, TickInfoIsPassedThrough)
	{
		TickScheduler scheduler{};
		float dt{ 0.0f };
		uint64_t frame{ 0 };

		TickFunction fn{};
		fn.BindLambda([&](const TickInfo& info)
			{
				dt = info.deltaSeconds;
				frame = info.frameNumber;
			});
		fn.SetGroup(TickGroup::Update);
		scheduler.Register(fn);

		scheduler.Tick(TickGroup::Update, MakeInfo(0.25f, 42));
		EXPECT_FLOAT_EQ(dt, 0.25f);
		EXPECT_EQ(frame, 42u);
	}

	TEST(TickSchedulerTest, DestructionUnregistersAutomatically)
	{
		TickScheduler scheduler{};
		int calls{ 0 };
		{
			TickFunction fn{};
			fn.BindLambda([&](const TickInfo&) { ++calls; });
			fn.SetGroup(TickGroup::Update);
			scheduler.Register(fn);
			EXPECT_TRUE(fn.IsRegistered());
		} // ディスパッチ外での破棄 = RAII 自動解除

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(calls, 0);
	}

	TEST(TickSchedulerTest, UnregisterSelfInsideCallbackIsSafe)
	{
		TickScheduler scheduler{};
		int calls{ 0 };

		TickFunction fn{};
		fn.BindLambda([&](const TickInfo&)
			{
				++calls;
				scheduler.Unregister(fn); // 自分自身の解除は callback 内でも安全
			});
		fn.SetGroup(TickGroup::Update);
		scheduler.Register(fn);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(calls, 1);
		EXPECT_FALSE(fn.IsRegistered());

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(calls, 1); // 以後呼ばれない
	}

	TEST(TickSchedulerTest, UnregisterLaterEntryInsideCallbackSkipsSameFrame)
	{
		TickScheduler scheduler{};
		int laterCalls{ 0 };

		TickFunction later{}; // 先に定義(destructor 順の都合)・後方に登録される
		TickFunction front{};

		front.BindLambda([&](const TickInfo&)
			{
				scheduler.Unregister(later); // 前方の callback が後方エントリを解除
			});
		front.SetGroup(TickGroup::Update);
		scheduler.Register(front);

		later.BindLambda([&](const TickInfo&) { ++laterCalls; });
		later.SetGroup(TickGroup::Update);
		scheduler.Register(later);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(laterCalls, 0); // 同フレームで呼ばれない(Unregister が返った時点で保証)
	}

	TEST(TickSchedulerTest, RegisterDuringDispatchActivatesAfterCurrentTickCall)
	{
		TickScheduler scheduler{};
		int sameGroupCalls{ 0 };
		int otherGroupCalls{ 0 };

		TickFunction sameGroup{};
		sameGroup.BindLambda([&](const TickInfo&) { ++sameGroupCalls; });
		sameGroup.SetGroup(TickGroup::FrameBegin);

		TickFunction otherGroup{};
		otherGroup.BindLambda([&](const TickInfo&) { ++otherGroupCalls; });
		otherGroup.SetGroup(TickGroup::PreRender);

		TickFunction registrar{};
		bool registered{ false };
		registrar.BindLambda([&](const TickInfo&)
			{
				if (!registered)
				{
					registered = true;
					scheduler.Register(sameGroup);  // 実行中グループ → この Tick 呼び出しでは呼ばれない
					scheduler.Register(otherGroup); // 別グループ → 同フレームの後続 Tick(PreRender) で呼ばれる
				}
			});
		registrar.SetGroup(TickGroup::FrameBegin);
		scheduler.Register(registrar);

		scheduler.Tick(TickGroup::FrameBegin, MakeInfo());
		EXPECT_EQ(sameGroupCalls, 0); // 実行中グループの同フレーム実行はしない

		scheduler.Tick(TickGroup::PreRender, MakeInfo());
		EXPECT_EQ(otherGroupCalls, 1); // 後続グループでは有効

		scheduler.Tick(TickGroup::FrameBegin, MakeInfo());
		EXPECT_EQ(sameGroupCalls, 1); // 次のディスパッチから有効
	}

	//------------------------------------------------------------------
	// concurrent tick(SetConcurrent): fork -> join -> sequential(overlap なし)
	//------------------------------------------------------------------

	TEST(TickSchedulerTest, ConcurrentTicksRunInParallelAndJoinBeforeSequential)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TickTest" } };
		TickScheduler scheduler{};
		scheduler.SetTaskSystem(&tasks);

		std::atomic<int> concurrentDone{ 0 };
		std::atomic<int32_t> started{ 0 };
		std::atomic<int32_t> sawBoth{ 0 };
		int seenBySequential{ -1 };

		// もう片方も始まるのを待つ。2 つが直列に回るなら時間切れになる。
		// 「worker で走る」は見ない: join で待つスレッド(ここではテストのスレッド)が、未着手の片方を引き取って実行することがある。
		const auto waitForBoth{ [&]
			{
				started.fetch_add(1, std::memory_order::acq_rel);
				for (int32_t spin{ 0 }; spin < 5'000'000 && started.load(std::memory_order::acquire) < 2; ++spin)
				{
					std::this_thread::yield();
				}
				if (started.load(std::memory_order::acquire) == 2)
				{
					sawBoth.fetch_add(1, std::memory_order::acq_rel);
				}
			} };

		TickFunction concurrentA{};
		concurrentA.BindLambda([&](const TickInfo&)
			{
				waitForBoth();
				concurrentDone.fetch_add(1, std::memory_order::relaxed);
			});
		concurrentA.SetGroup(TickGroup::Update);
		concurrentA.SetConcurrent(true);
		scheduler.Register(concurrentA);

		TickFunction concurrentB{};
		concurrentB.BindLambda([&](const TickInfo&)
			{
				waitForBoth();
				concurrentDone.fetch_add(1, std::memory_order::relaxed);
			});
		concurrentB.SetGroup(TickGroup::Update);
		concurrentB.SetConcurrent(true);
		scheduler.Register(concurrentB);

		TickFunction sequential{};
		sequential.BindLambda([&](const TickInfo&)
			{
				// join 済み = concurrent の結果が sequential から見える(overlap なしの契約)。
				seenBySequential = concurrentDone.load(std::memory_order::relaxed);
			});
		sequential.SetGroup(TickGroup::Update);
		scheduler.Register(sequential);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(sawBoth.load(), 2);
		EXPECT_EQ(concurrentDone.load(), 2);
		EXPECT_EQ(seenBySequential, 2);

		scheduler.Unregister(concurrentA);
		scheduler.Unregister(concurrentB);
		scheduler.Unregister(sequential);
		tasks.Shutdown();
	}

	TEST(TickSchedulerTest, SequentialOrderUnchangedWithTaskSystem)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TickTest" } };
		TickScheduler scheduler{};
		scheduler.SetTaskSystem(&tasks);

		std::vector<int> order{};
		TickFunction a{};
		a.BindLambda([&](const TickInfo&) { order.push_back(1); });
		a.SetGroup(TickGroup::Update);
		scheduler.Register(a);
		TickFunction b{};
		b.BindLambda([&](const TickInfo&) { order.push_back(2); });
		b.SetGroup(TickGroup::Update);
		scheduler.Register(b);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(order, (std::vector<int>{ 1, 2 }));

		scheduler.Unregister(a);
		scheduler.Unregister(b);
		tasks.Shutdown();
	}

	TEST(TickSchedulerTest, SingleThreadedModeRunsConcurrentInline)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TickTest" } };
		tasks.SetSingleThreaded(true); // デバッグモード: fork せず呼び出しスレッドで inline 実行
		TickScheduler scheduler{};
		scheduler.SetTaskSystem(&tasks);

		bool ranOnWorker{ true };
		std::thread::id ranOn{};

		TickFunction concurrent{};
		concurrent.BindLambda([&](const TickInfo&)
			{
				ranOnWorker = zen::TaskSystem::IsWorkerThread();
				ranOn = std::this_thread::get_id();
			});
		concurrent.SetGroup(TickGroup::Update);
		concurrent.SetConcurrent(true);
		scheduler.Register(concurrent);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_FALSE(ranOnWorker);                          // worker では走らない
		EXPECT_EQ(ranOn, std::this_thread::get_id());       // 呼び出しスレッドで inline 実行

		scheduler.Unregister(concurrent);
		tasks.Shutdown();
	}

	TEST(TickSchedulerTest, ConcurrentFallsBackToSequentialWithoutTaskSystem)
	{
		TickScheduler scheduler{};
		std::vector<int> order{};

		TickFunction concurrent{};
		concurrent.BindLambda([&](const TickInfo&)
			{
				EXPECT_FALSE(zen::TaskSystem::IsWorkerThread());
				order.push_back(1);
			});
		concurrent.SetGroup(TickGroup::Update);
		concurrent.SetConcurrent(true);
		scheduler.Register(concurrent);

		TickFunction sequential{};
		sequential.BindLambda([&](const TickInfo&) { order.push_back(2); });
		sequential.SetGroup(TickGroup::Update);
		scheduler.Register(sequential);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(order, (std::vector<int>{ 1, 2 })); // 登録順の位置で逐次実行される
	}

#if ZEN_ENABLE_ASSERT
	// アサーションを致命化せず回数だけ数えるスコープハンドラ(契約違反検出の実証用)。
	struct ScopedAssertCounter final
	{
		int count{ 0 };
		zen::AssertionHandler previous{};
		static inline ScopedAssertCounter* s_active{ nullptr };
		ScopedAssertCounter()
		{
			s_active = this;
			previous = zen::SetAssertionHandler([](const zen::AssertionFailure&) noexcept -> zen::AssertionAction
				{
					if (s_active != nullptr) { ++s_active->count; }
					return zen::AssertionAction::Continue;
				});
		}
		~ScopedAssertCounter()
		{
			(void)zen::SetAssertionHandler(previous);
			s_active = nullptr;
		}
	};

	TEST(TickSchedulerTest, ReentrantTickAsserts)
	{
		TickScheduler scheduler{};
		int calls{ 0 };

		TickFunction fn{};
		fn.BindLambda([&](const TickInfo& info)
			{
				++calls;
				ScopedAssertCounter counter{};
				scheduler.Tick(TickGroup::Update, info); // 再入 = 契約違反(防御 return で無害)
				EXPECT_EQ(counter.count, 1);
			});
		fn.SetGroup(TickGroup::Update);
		scheduler.Register(fn);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(calls, 1); // 再入は実行されない
	}

	int g_destroyAssertCount{ -1 }; // 破棄後は closure のキャプチャに触れないため、結果はグローバルへ書く

	TEST(TickSchedulerTest, DestroyInsideOwnCallbackAsserts)
	{
		TickScheduler scheduler{};
		auto fn{ std::make_unique<TickFunction>() };
		g_destroyAssertCount = -1;

		fn->BindLambda([&fn](const TickInfo&)
			{
				ScopedAssertCounter counter{};      // スタックローカル(破棄の影響を受けない)
				fn.reset();                         // 実行中の callback 内での破棄 = 契約違反(assert で検出)
				g_destroyAssertCount = counter.count; // 以後キャプチャへは触らない(closure は破棄済み)
			});
		fn->SetGroup(TickGroup::Update);
		scheduler.Register(*fn);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_EQ(g_destroyAssertCount, 1);
	}

	TEST(TickSchedulerTest, UnregisterFromWorkerAssertsAndIsNoOp)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TickTest" } };
		TickScheduler scheduler{};
		scheduler.SetTaskSystem(&tasks);

		int workerAsserts{ -1 };
		TickFunction sacrificial{};
		sacrificial.BindLambda([](const TickInfo&) {});
		sacrificial.SetGroup(TickGroup::PostRender); // 別グループ(実行はしない)
		scheduler.Register(sacrificial);

		TickFunction concurrent{};
		concurrent.BindLambda([&](const TickInfo&)
			{
				ScopedAssertCounter counter{};
				scheduler.Unregister(sacrificial); // worker からの解除 = 契約違反(no-op)
				workerAsserts = counter.count;
			});
		concurrent.SetGroup(TickGroup::Update);
		concurrent.SetConcurrent(true);
		scheduler.Register(concurrent);

		scheduler.Tick(TickGroup::Update, MakeInfo());
		EXPECT_GE(workerAsserts, 1);
		EXPECT_TRUE(sacrificial.IsRegistered()); // no-op = 登録は維持される

		scheduler.Unregister(concurrent);
		scheduler.Unregister(sacrificial);
		tasks.Shutdown();
	}

	TEST(TickSchedulerTest, SetGroupWhileRegisteredAsserts)
	{
		TickScheduler scheduler{};
		TickFunction fn{};
		fn.BindLambda([](const TickInfo&) {});
		fn.SetGroup(TickGroup::Update);
		scheduler.Register(fn);

		ScopedAssertCounter counter{};
		fn.SetGroup(TickGroup::PreRender); // 登録中の変更 = 契約違反(防御 return で状態不変)
		EXPECT_EQ(counter.count, 1);
		EXPECT_EQ(fn.Group(), TickGroup::Update);
	}
#endif
}
