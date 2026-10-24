#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>
#include <ZnEngine/Entity/World.h>
#include <gtest/gtest.h>

// デバッグ用 Pause/Step のゲーム時計(Docs/Design/PlayPause.md §2・§8、GameTime.md §1)。
namespace zen
{
	namespace
	{
		constexpr float kFixed{ 1.0f / 60.0f };

		struct ClockWorld final
		{
			World world{};
			WorldGameClock* clock{ nullptr };
			WorldGameplayGate* gate{ nullptr };

			ClockWorld()
			{
				world.Subsystems().Register<WorldGameplayGate>();
				world.Subsystems().Register<WorldGameClock>();
				EXPECT_TRUE(world.Subsystems().Initialize());
				clock = FindGameClock(world);
				gate = world.Subsystems().Get<WorldGameplayGate>();
				clock->SetFixedStep(kFixed, 4);
			}
			~ClockWorld() { world.Subsystems().Deinitialize(); }

			/** 1 フレーム回す(先頭で確定 → シミュレーション後に積算)。 */
			float Frame(const float realDelta)
			{
				clock->BeginFrame(realDelta);
				const float delta{ clock->WorldDeltaSeconds() };
				clock->EndSimulation();
				return delta;
			}
		};
	}

	// 時計を持たない World(EditorWorld・プレビュー)は実時間の dt をそのまま使う。
	TEST(WorldGameClockTest, WorldWithoutClockUsesRealDelta)
	{
		World world{};
		EXPECT_TRUE(world.Subsystems().Initialize());
		EXPECT_EQ(FindGameClock(world), nullptr);
		EXPECT_TRUE(IsGameAdvancing(world));
		EXPECT_FLOAT_EQ(WorldDeltaSeconds(world, 0.02f), 0.02f);
		EXPECT_FLOAT_EQ(UiDeltaSeconds(world, 0.02f), 0.02f);
		world.Subsystems().Deinitialize();
	}

	// 通常は実時間で進み、Pause 中は 0、Step は Step 幅(既定 = 固定刻み)。解除後は実時間。
	TEST(WorldGameClockTest, PauseStopsAndStepAdvancesByStepWidth)
	{
		ClockWorld w{};
		w.clock->SetStartTime(100.0);
		EXPECT_FLOAT_EQ(w.Frame(0.02f), 0.02f);
		EXPECT_DOUBLE_EQ(w.clock->WorldTimeSeconds(), 100.0 + 0.02f);

		w.clock->SetPauseRequested(true);
		for (int i = 0; i < 5; ++i)
		{
			EXPECT_FLOAT_EQ(w.Frame(0.02f), 0.0f);
			EXPECT_FALSE(w.clock->IsAdvancing());
		}
		const double pausedAt{ w.clock->WorldTimeSeconds() };
		EXPECT_DOUBLE_EQ(pausedAt, 100.0 + 0.02f); // 止まっている間は積まれない

		w.clock->RequestSteps(1);
		EXPECT_FLOAT_EQ(w.Frame(0.5f), kFixed); // 実時間(ボタンの間隔)ではなく Step 幅
		EXPECT_TRUE(w.clock->IsStepFrame());
		EXPECT_FLOAT_EQ(w.Frame(0.02f), 0.0f);  // Step は 1 フレームだけ

		w.clock->SetPauseRequested(false);
		EXPECT_FLOAT_EQ(w.Frame(0.03f), 0.03f);
	}

	// 複数の Step は 1 フレームに 1 つずつ消費する。解除すると積み残しは捨てる。
	TEST(WorldGameClockTest, StepsAreConsumedOnePerFrameAndDroppedOnResume)
	{
		ClockWorld w{};
		w.clock->RequestSteps(3); // Pause していなければ Pause してから積む
		EXPECT_TRUE(w.clock->IsPauseRequested());
		EXPECT_FLOAT_EQ(w.Frame(0.02f), kFixed);
		EXPECT_FLOAT_EQ(w.Frame(0.02f), kFixed);
		EXPECT_EQ(w.clock->PendingSteps(), 1u);
		w.clock->SetPauseRequested(false);
		EXPECT_EQ(w.clock->PendingSteps(), 0u);
		w.clock->SetPauseRequested(true);
		EXPECT_FLOAT_EQ(w.Frame(0.02f), 0.0f);
	}

	// 「直前の dt」の Step 幅: 最後の通常実行フレームの dt。Pause 中・Step では更新しない。履歴なしは固定刻み、
	// 大きな処理落ちは固定刻み × 最大ステップ数で打ち切る(Docs/Design/PlayPause.md §8)。
	TEST(WorldGameClockTest, LastNormalDeltaStepWidth)
	{
		ClockWorld w{};
		w.clock->SetStepMode(WorldGameClock::StepMode::LastNormalDelta);
		EXPECT_FLOAT_EQ(w.clock->StepWidthSeconds(), kFixed); // 実行履歴なし

		(void)w.Frame(0.05f);
		w.clock->SetPauseRequested(true);
		(void)w.Frame(0.9f); // Pause 中の実時間は記録しない
		w.clock->RequestSteps(1);
		EXPECT_FLOAT_EQ(w.Frame(0.7f), 0.05f); // Step のフレームの実時間も記録しない
		EXPECT_FLOAT_EQ(w.clock->LastNormalDeltaSeconds(), 0.05f);

		w.clock->SetPauseRequested(false);
		(void)w.Frame(1.0f); // 大きな処理落ち
		EXPECT_FLOAT_EQ(w.clock->StepWidthSeconds(), kFixed * 4.0f);
	}

	// 予約: 門が閉じている間は止めない。フレームの途中で門が開いたら(準備完了の瞬間)そのフレームの残りから止める。
	TEST(WorldGameClockTest, ReservedPauseTakesEffectWhenGateOpensMidFrame)
	{
		ClockWorld w{};
		w.gate->SetOpen(false);
		w.clock->SetPauseRequested(true);
		EXPECT_TRUE(w.clock->IsPauseReserved());
		EXPECT_FLOAT_EQ(w.Frame(0.02f), 0.02f); // 予約中は進む(準備中の World はまだ始まっていない)

		const double before{ w.clock->WorldTimeSeconds() };
		w.clock->BeginFrame(0.02f);
		EXPECT_TRUE(w.clock->IsAdvancing());
		w.gate->SetOpen(true); // 準備完了の瞬間(C# の Update の中)
		EXPECT_TRUE(w.clock->IsPauseEffective());
		EXPECT_FALSE(w.clock->IsAdvancing());           // 同じフレームの物理・アニメはここから進まない
		EXPECT_FLOAT_EQ(w.clock->WorldDeltaSeconds(), 0.0f);
		w.clock->EndSimulation();
		EXPECT_DOUBLE_EQ(w.clock->WorldTimeSeconds(), before); // 途中で止まったフレームは積まない

		EXPECT_FLOAT_EQ(w.Frame(0.02f), 0.0f); // 以後は止まったフレーム
	}

	// simulation tick(GameVerificationLoop.md §3): 門が開いていて進めたフレームだけ数える。準備中と止まったフレームは数えない。
	// 準備完了の瞬間に止まったフレーム(予約 Pause)も数えない = 準備完了・未開始が tick 0。
	TEST(WorldGameClockTest, TickCountsOnlyAdvancingFramesWithGateOpen)
	{
		ClockWorld w{};
		w.gate->SetOpen(false);
		w.Frame(0.016f);
		w.Frame(0.016f);
		EXPECT_EQ(w.clock->Tick(), 0u) << "準備中(門が閉じている)は数えない";
		w.gate->SetOpen(true);
		w.Frame(0.016f);
		w.Frame(0.016f);
		EXPECT_EQ(w.clock->Tick(), 2u);
		w.clock->SetPauseRequested(true);
		w.Frame(0.016f);
		EXPECT_EQ(w.clock->Tick(), 2u) << "止まったフレームは数えない";
		w.clock->RequestSteps(3);
		w.Frame(0.016f);
		w.Frame(0.016f);
		w.Frame(0.016f);
		w.Frame(0.016f);
		EXPECT_EQ(w.clock->Tick(), 5u) << "Step は 1 フレーム 1 tick";
		// 予約 Pause: 門が閉じている間は進む(数えない)。開いた瞬間に止まる(そのフレームも数えない)。
		ClockWorld r{};
		r.gate->SetOpen(false);
		r.clock->SetPauseRequested(true);
		r.clock->BeginFrame(0.016f);
		r.gate->SetOpen(true);
		r.clock->EndSimulation();
		EXPECT_EQ(r.clock->Tick(), 0u);
		r.clock->RequestSteps(1);
		r.Frame(0.016f);
		EXPECT_EQ(r.clock->Tick(), 1u);
	}
}
