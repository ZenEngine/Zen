#include <ZnWorldPartition/WorldStreamer.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

// World Partition の状態遷移(Docs/Design/WorldPartition.md §14.3〜§14.5)。World を使わず、受け手の呼び出しの列で確かめる。
namespace zen::test
{
	using namespace zen::wp;

	namespace
	{
		/** 呼ばれた順を記録する受け手。prepareFrames = Ready まで何回 Pending を返すか。failCells = 失敗させるセル。 */
		class RecordingHandler final : public CellContentHandler
		{
		public:
			[[nodiscard]] PrepareStatus Prepare(const uint32_t cell, const bool synchronous) override
			{
				log.push_back("P" + std::to_string(cell));
				if (std::find(failCells.begin(), failCells.end(), cell) != failCells.end())
				{
					return PrepareStatus::Failed;
				}
				if (synchronous)
				{
					return PrepareStatus::Ready;
				}
				uint32_t& count{ progress[cell] };
				return ++count > prepareFrames ? PrepareStatus::Ready : PrepareStatus::Pending;
			}
			void Activate(const uint32_t cell) override
			{
				log.push_back("A" + std::to_string(cell));
				++active;
			}
			void Deactivate(const uint32_t cell) override
			{
				log.push_back("D" + std::to_string(cell));
				--active;
			}
			void Release(const uint32_t cell) override
			{
				log.push_back("R" + std::to_string(cell));
				progress[cell] = 0;
			}
			[[nodiscard]] uint32_t Count(const char kind) const
			{
				return static_cast<uint32_t>(std::count_if(log.begin(), log.end(), [&](const std::string& entry) { return entry[0] == kind; }));
			}

			std::vector<std::string> log{};
			std::unordered_map<uint32_t, uint32_t> progress{};
			std::vector<uint32_t> failCells{};
			uint32_t prepareFrames{ 0 };
			int32_t active{ 0 };
		};

		/** 一列に並んだセル(x = 0..count-1, z = 0)。セル 100 m・ロード距離 150 m。 */
		[[nodiscard]] WorldPartitionManifest MakeRow(const uint32_t count, const bool block = false)
		{
			WorldPartitionManifest manifest{};
			GridDesc grid{};
			grid.name = u8"Main";
			grid.cellSize = 100.0f;
			grid.loadingRange = 150.0f;
			grid.blockOnSlowStreaming = block;
			manifest.grids.push_back(grid);
			for (uint32_t x{ 0 }; x < count; ++x)
			{
				CellDesc cell{};
				cell.key = CellKey{ 0, static_cast<int32_t>(x), 0 };
				cell.bounds = Aabb{ Vector3f{ x * 100.0f + 40.0f, 0.0f, 40.0f }, Vector3f{ x * 100.0f + 60.0f, 10.0f, 60.0f } };
				manifest.cells.push_back(std::move(cell));
			}
			return manifest;
		}

		[[nodiscard]] StreamingSource SourceAt(const float x, const float z = 50.0f)
		{
			StreamingSource source{};
			source.position = Vector3f{ x, 0.0f, z };
			return source;
		}

		StreamingBudget Unlimited()
		{
			StreamingBudget budget{};
			budget.maxPreparing = 100;
			budget.maxActivations = 100;
			budget.maxDeactivations = 100;
			budget.timeBudgetMs = 1000.0;
			return budget;
		}
	}

	/** ロード距離内のセルだけが Active になり、source が離れると(余白を越えて)外れる。順序は Deactivate → Release。 */
	TEST(WorldStreamer, CellsFollowSourceWithinLoadingRange)
	{
		const WorldPartitionManifest manifest{ MakeRow(10) };
		RecordingHandler handler{};
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		const StreamingSource source{ SourceAt(50.0f) }; // セル 0 の中
		streamer.SetSources({ &source, 1 });
		streamer.Update(Unlimited(), false);
		// セル 0(距離 0)・1(50 m)・2(150 m)。3 は 250 m。
		EXPECT_EQ(streamer.GetState(0), CellState::Active);
		EXPECT_EQ(streamer.GetState(1), CellState::Active);
		EXPECT_EQ(streamer.GetState(2), CellState::Active);
		EXPECT_EQ(streamer.GetState(3), CellState::Unloaded);
		EXPECT_TRUE(streamer.IsStreamingCompleted());

		const StreamingSource moved{ SourceAt(850.0f) }; // セル 8 の中
		streamer.SetSources({ &moved, 1 });
		streamer.Update(Unlimited(), false);
		EXPECT_EQ(streamer.GetState(0), CellState::Unloaded);
		EXPECT_EQ(streamer.GetState(8), CellState::Active);
		EXPECT_EQ(handler.active, 4) << "セル 6〜9(セル 6 は距離ちょうど 150 m = 範囲内)";
		// セル 0 は Deactivate の後で Release
		const auto d0{ std::find(handler.log.begin(), handler.log.end(), "D0") };
		const auto r0{ std::find(handler.log.begin(), handler.log.end(), "R0") };
		ASSERT_NE(d0, handler.log.end());
		ASSERT_NE(r0, handler.log.end());
		EXPECT_LT(d0, r0);
		streamer.Shutdown();
		EXPECT_EQ(handler.active, 0) << "Shutdown が公開を外していない";
	}

	/** 境界での出入り: 要っているセルはロード距離 + 余白まで外さない。 */
	TEST(WorldStreamer, UnloadMarginPreventsThrashing)
	{
		const WorldPartitionManifest manifest{ MakeRow(4) };
		RecordingHandler handler{};
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingBudget budget{ Unlimited() };
		budget.unloadMargin = 20.0f;
		// セル 2 の四角は x = 200..300。source x = 55 → 距離 145(内)
		StreamingSource source{ SourceAt(55.0f) };
		streamer.SetSources({ &source, 1 });
		streamer.Update(budget, false);
		ASSERT_EQ(streamer.GetState(2), CellState::Active);
		source = SourceAt(45.0f); // 距離 155(ロード距離の外・余白の内)
		streamer.SetSources({ &source, 1 });
		streamer.Update(budget, false);
		EXPECT_EQ(streamer.GetState(2), CellState::Active) << "余白の内で外した";
		source = SourceAt(25.0f); // 距離 175(余白の外)
		streamer.SetSources({ &source, 1 });
		streamer.Update(budget, false);
		EXPECT_EQ(streamer.GetState(2), CellState::Unloaded);
		// 外した後は、余白ではなくロード距離で入る(距離 155 では入らない)
		source = SourceAt(45.0f);
		streamer.SetSources({ &source, 1 });
		streamer.Update(budget, false);
		EXPECT_EQ(streamer.GetState(2), CellState::Unloaded);
		streamer.Shutdown();
	}

	/** 予算: 1 回の公開数を絞ると数回に分かれ、進行方向(速度)のセルが先に公開される。 */
	TEST(WorldStreamer, BudgetSplitsWorkAndVelocityOrdersCells)
	{
		const WorldPartitionManifest manifest{ MakeRow(5) };
		RecordingHandler handler{};
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingBudget budget{ Unlimited() };
		budget.maxActivations = 1;
		StreamingSource source{ SourceAt(250.0f) }; // セル 2 の中。1 と 3 が等距離
		source.velocity = Vector3f{ -30.0f, 0.0f, 0.0f }; // 左(x の負)へ進む
		streamer.SetSources({ &source, 1 });
		streamer.Update(budget, false);
		EXPECT_EQ(streamer.GetStats().activated, 1u);
		EXPECT_EQ(streamer.GetState(2), CellState::Active) << "足元が先";
		streamer.Update(budget, false);
		EXPECT_EQ(streamer.GetState(1), CellState::Active) << "進行方向のセルが先";
		EXPECT_EQ(streamer.GetState(3), CellState::Prepared);
		EXPECT_FALSE(streamer.IsStreamingCompleted());
		for (uint32_t i{ 0 }; i < 4; ++i)
		{
			streamer.Update(budget, false);
		}
		EXPECT_TRUE(streamer.IsStreamingCompleted());
		streamer.Shutdown();
	}

	/** 準備が何フレームかかかる間に要らなくなったら、公開せずに捨てる(Release だけ。Deactivate は呼ばない)。 */
	TEST(WorldStreamer, CancelWhilePreparingOnlyReleases)
	{
		const WorldPartitionManifest manifest{ MakeRow(3) };
		RecordingHandler handler{};
		handler.prepareFrames = 3;
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingSource source{ SourceAt(50.0f) };
		streamer.SetSources({ &source, 1 });
		streamer.Update(Unlimited(), false);
		ASSERT_EQ(streamer.GetState(0), CellState::Preparing);
		source = SourceAt(5000.0f); // 遠くへ
		streamer.SetSources({ &source, 1 });
		streamer.Update(Unlimited(), false);
		EXPECT_EQ(streamer.GetState(0), CellState::Unloaded);
		EXPECT_EQ(handler.Count('A'), 0u);
		EXPECT_EQ(handler.Count('D'), 0u) << "公開していないものを外した";
		EXPECT_GE(handler.Count('R'), 1u);
		streamer.Shutdown();
	}

	/** 準備の失敗は Failed のまま繰り返さない。目標が外れれば Unloaded へ戻り、また要れば試す。 */
	TEST(WorldStreamer, FailedCellIsNotRetriedUntilUnloaded)
	{
		const WorldPartitionManifest manifest{ MakeRow(2) };
		RecordingHandler handler{};
		handler.failCells = { 0 };
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingSource source{ SourceAt(50.0f) };
		streamer.SetSources({ &source, 1 });
		for (uint32_t i{ 0 }; i < 5; ++i)
		{
			streamer.Update(Unlimited(), false);
		}
		EXPECT_EQ(streamer.GetState(0), CellState::Failed);
		EXPECT_EQ(std::count(handler.log.begin(), handler.log.end(), "P0"), 1) << "失敗したセルを毎回やり直した";
		EXPECT_FALSE(streamer.IsStreamingCompleted()) << "失敗を完了として報告した";
		EXPECT_FALSE(streamer.IsRegionActive(Aabb{ Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 10.0f, 0.0f, 10.0f } }));
		source = SourceAt(5000.0f);
		streamer.SetSources({ &source, 1 });
		streamer.Update(Unlimited(), false);
		EXPECT_EQ(streamer.GetState(0), CellState::Unloaded);
		streamer.Shutdown();
	}

	/** 目標 Loaded の source は準備までで止める(公開しない)。Activated の source が来れば公開する(高い方で合成)。 */
	TEST(WorldStreamer, LoadedTargetPreparesWithoutActivating)
	{
		const WorldPartitionManifest manifest{ MakeRow(3) };
		RecordingHandler handler{};
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingSource preload{ SourceAt(50.0f) };
		preload.target = CellTargetState::Loaded;
		streamer.SetSources({ &preload, 1 });
		streamer.Update(Unlimited(), false);
		EXPECT_EQ(streamer.GetState(0), CellState::Prepared);
		EXPECT_EQ(handler.active, 0);
		const StreamingSource both[2]{ preload, SourceAt(50.0f) };
		streamer.SetSources(both);
		streamer.Update(Unlimited(), false);
		EXPECT_EQ(streamer.GetState(0), CellState::Active);
		streamer.Shutdown();
	}

	/** 止める指定: 止める格子の足元のセルが Active でない間は source が止められる。同期の Update は待って全部進める。 */
	TEST(WorldStreamer, BlockingSourceAndSynchronousUpdate)
	{
		const WorldPartitionManifest manifest{ MakeRow(3, /*block*/ true) };
		RecordingHandler handler{};
		handler.prepareFrames = 5;
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingSource source{ SourceAt(150.0f) };
		source.blockOnSlowStreaming = true;
		streamer.SetSources({ &source, 1 });
		streamer.Update(Unlimited(), false);
		EXPECT_TRUE(streamer.IsSourceBlocked(0));
		EXPECT_EQ(streamer.GetStats().blockedSources, 1u);
		streamer.Update(Unlimited(), /*synchronous*/ true);
		EXPECT_FALSE(streamer.IsSourceBlocked(0));
		EXPECT_TRUE(streamer.IsStreamingCompleted());
		EXPECT_TRUE(streamer.IsRegionActive(Aabb{ Vector3f{ 100.0f, 0.0f, 0.0f }, Vector3f{ 200.0f, 0.0f, 100.0f } }));
		streamer.Shutdown();
	}

	/** 往復を繰り返しても公開と取り外しが釣り合い、二重の公開・解放が無い。 */
	TEST(WorldStreamer, RepeatedRoundTripsStayBalanced)
	{
		const WorldPartitionManifest manifest{ MakeRow(20) };
		RecordingHandler handler{};
		handler.prepareFrames = 1;
		WorldStreamer streamer{};
		streamer.Reset(&manifest, &handler);
		StreamingBudget budget{};
		budget.maxActivations = 2;
		budget.maxDeactivations = 2;
		for (uint32_t step{ 0 }; step < 2000; ++step)
		{
			const float phase{ static_cast<float>(step % 200) / 100.0f }; // 0..2
			const float x{ (phase < 1.0f ? phase : 2.0f - phase) * 1900.0f + 50.0f };
			StreamingSource source{ SourceAt(x) };
			streamer.SetSources({ &source, 1 });
			streamer.Update(budget, false);
			uint32_t active{ 0 };
			for (uint32_t cell{ 0 }; cell < streamer.CellCount(); ++cell)
			{
				active += streamer.GetState(cell) == CellState::Active ? 1 : 0;
			}
			ASSERT_EQ(static_cast<int32_t>(active), handler.active) << "公開数がずれた(step " << step << ")";
			ASSERT_LE(active, 6u) << "外れずに溜まっている";
		}
		streamer.Shutdown();
		EXPECT_EQ(handler.active, 0);
		EXPECT_EQ(handler.Count('A'), handler.Count('D'));
	}
}
