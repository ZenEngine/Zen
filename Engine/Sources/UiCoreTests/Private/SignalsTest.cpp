#include <gtest/gtest.h>

#include <ZnCore/Memory/Memory.h>
#include <ZnUiCore/Signals/UiBindingScheduler.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnUiCore/Signals/UiComputed.h>
#include <ZnUiCore/Signals/UiState.h>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiSignals, EffectRunsOnceOnBind)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> value{ 1 };

		int runCount{ 0 };
		int observed{ 0 };
		scope.AddEffect(scheduler, [&] { ++runCount; observed = value.Get(); });

		EXPECT_EQ(runCount, 1);
		EXPECT_EQ(observed, 1);
		EXPECT_FALSE(scheduler.HasPendingWork());
	}

	TEST(UiSignals, SetSameValueDoesNotNotify)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> value{ 42 };

		int runCount{ 0 };
		scope.AddEffect(scheduler, [&] { ++runCount; (void)value.Get(); });

		value.Set(42);
		EXPECT_FALSE(scheduler.HasPendingWork());
		scheduler.Flush();
		EXPECT_EQ(runCount, 1);
	}

	TEST(UiSignals, FrameBatchingCoalescesSets)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> value{ 0 };

		int runCount{ 0 };
		int observed{ -1 };
		scope.AddEffect(scheduler, [&] { ++runCount; observed = value.Get(); });

		value.Set(1);
		value.Set(2);
		value.Set(3);
		EXPECT_EQ(runCount, 1);	// Flush まで実行されない
		scheduler.Flush();
		EXPECT_EQ(runCount, 2);	// 3回の Set が1回の実行に合流
		EXPECT_EQ(observed, 3);
	}

	TEST(UiSignals, ComputedRecomputesOnlyWhenDirty)
	{
		UiState<int> value{ 2 };
		int computeCount{ 0 };
		UiComputed<int> doubled{ [&] { ++computeCount; return value.Get() * 2; } };

		EXPECT_EQ(doubled.Get(), 4);
		EXPECT_EQ(doubled.Get(), 4);
		EXPECT_EQ(computeCount, 1);	// clean なら再計算しない

		value.Set(5);
		EXPECT_EQ(computeCount, 1);	// 無効化のみ(pull まで再計算しない)
		EXPECT_EQ(doubled.Get(), 10);
		EXPECT_EQ(computeCount, 2);
	}

	TEST(UiSignals, DiamondDependencyNoGlitch)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> source{ 1 };
		UiComputed<int> left{ [&] { return source.Get() * 2; } };
		UiComputed<int> right{ [&] { return source.Get() + 1; } };

		int runCount{ 0 };
		int observed{ 0 };
		scope.AddEffect(scheduler, [&] { ++runCount; observed = left.Get() + right.Get(); });
		EXPECT_EQ(runCount, 1);
		EXPECT_EQ(observed, 1 * 2 + 1 + 1);

		source.Set(3);
		scheduler.Flush();
		EXPECT_EQ(runCount, 2);	// 両経路から汚れても実行は1回
		EXPECT_EQ(observed, 3 * 2 + 3 + 1);	// 中間値の混在(glitch)を見ない
	}

	TEST(UiSignals, BranchDependencyRetracks)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<bool> useFirst{ false };
		UiState<int> first{ 10 };
		UiState<int> second{ 20 };

		int runCount{ 0 };
		int observed{ 0 };
		scope.AddEffect(scheduler, [&] { ++runCount; observed = useFirst.Get() ? first.Get() : second.Get(); });
		EXPECT_EQ(observed, 20);

		// 読んでいない分岐(first)の変更では汚れない。
		first.Set(11);
		EXPECT_FALSE(scheduler.HasPendingWork());
		scheduler.Flush();
		EXPECT_EQ(runCount, 1);

		// 分岐を切り替えると依存集合が入れ替わる。
		useFirst.Set(true);
		scheduler.Flush();
		EXPECT_EQ(runCount, 2);
		EXPECT_EQ(observed, 11);

		// 今度は second の変更では汚れない。
		second.Set(21);
		EXPECT_FALSE(scheduler.HasPendingWork());
		first.Set(12);
		scheduler.Flush();
		EXPECT_EQ(runCount, 3);
		EXPECT_EQ(observed, 12);
	}

	TEST(UiSignals, ScopeResetDisconnects)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> value{ 0 };

		int runCount{ 0 };
		scope.AddEffect(scheduler, [&] { ++runCount; (void)value.Get(); });
		EXPECT_EQ(scope.NumEffects(), 1u);

		scope.Reset();
		EXPECT_EQ(scope.NumEffects(), 0u);

		value.Set(1);
		EXPECT_FALSE(scheduler.HasPendingWork());	// 購読ごと外れている
		scheduler.Flush();
		EXPECT_EQ(runCount, 1);
	}

	TEST(UiSignals, EffectDestroyedWhileQueuedIsSkipped)
	{
		UiBindingScheduler scheduler{};
		UiState<int> value{ 0 };

		int runCount{ 0 };
		{
			UiBindingScope scope{};
			scope.AddEffect(scheduler, [&] { ++runCount; (void)value.Get(); });
			value.Set(1);
			EXPECT_TRUE(scheduler.HasPendingWork());
			// キューに載ったまま unmount(スコープ破棄)される。
		}
		scheduler.Flush();	// 破棄済み effect は実行されない(クラッシュしない)
		EXPECT_EQ(runCount, 1);
	}

	TEST(UiSignals, EffectWritingStateReschedulesSameFlush)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> source{ 0 };
		UiState<int> derived{ 0 };

		// effect A が別 state を書き、effect B がそれを読む(連鎖は同一 Flush 内で解決)。
		scope.AddEffect(scheduler, [&] { derived.Set(source.Get() * 10); });
		int observed{ -1 };
		scope.AddEffect(scheduler, [&] { observed = derived.Get(); });
		EXPECT_EQ(observed, 0);

		source.Set(3);
		scheduler.Flush();
		EXPECT_EQ(observed, 30);
	}

	TEST(UiSignals, SteadyStateFlushIsAllocationFree)
	{
		UiBindingScheduler scheduler{};
		UiBindingScope scope{};
		UiState<int> value{ 0 };

		int observed{ 0 };
		scope.AddEffect(scheduler, [&] { observed = value.Get(); });

		// ウォームアップ(キュー・依存配列・購読配列の容量を確定させる)。
		for (int i{ 1 }; i <= 8; ++i)
		{
			value.Set(i);
			scheduler.Flush();
		}

		// 変化フレーム: Set → Flush → effect 再実行。容量再利用でヒープアロケ0。
		const Memory::Snapshot beforeChanges{ Memory::CaptureSnapshot() };
		for (int i{ 100 }; i < 200; ++i)
		{
			value.Set(i);
			scheduler.Flush();
		}
		const Memory::Snapshot afterChanges{ Memory::CaptureSnapshot() };
		EXPECT_EQ(afterChanges.totalAllocations, beforeChanges.totalAllocations); // 累積の確保回数
		EXPECT_EQ(observed, 199);

		// 定常フレーム(変更なし): Flush は空判定のみ。
		const Memory::Snapshot beforeSteady{ Memory::CaptureSnapshot() };
		for (int i{ 0 }; i < 100; ++i)
		{
			scheduler.Flush();
		}
		const Memory::Snapshot afterSteady{ Memory::CaptureSnapshot() };
		EXPECT_EQ(afterSteady.totalAllocations, beforeSteady.totalAllocations); // 累積の確保回数
	}
}
