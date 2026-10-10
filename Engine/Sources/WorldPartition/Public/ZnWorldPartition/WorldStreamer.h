#pragma once
#include <ZnWorldPartition/WorldPartitionManifest.h>

#include <cstdint>
#include <limits>
#include <vector>

namespace zen::wp
{
	/**
	* セルの中身を出し入れする受け手(Docs/Design/WorldPartition.md §14.3)。WorldStreamer が状態遷移の順に呼ぶ。
	* - Prepare: 失敗し得る準備(資産のロード・復号)。Preparing の間は毎回呼ばれる。synchronous = true のときは
	*   終わるまで返らない(Ready か Failed)。まだ何も公開しない
	* - Activate: 公開(World へ出す)。**失敗しない**。Prepared のときだけ呼ばれる
	* - Deactivate: 公開を外す(Active → Prepared)
	* - Release: 準備の結果を捨てる(Preparing / Prepared / Failed → Unloaded)。公開中には呼ばれない
	*/
	class ZNWORLDPARTITION_API CellContentHandler
	{
	public:
		enum class PrepareStatus : uint8_t
		{
			Pending,
			Ready,
			Failed,
		};

		virtual ~CellContentHandler() = default;
		[[nodiscard]] virtual PrepareStatus Prepare(uint32_t cell, bool synchronous) = 0;
		virtual void Activate(uint32_t cell) = 0;
		virtual void Deactivate(uint32_t cell) = 0;
		virtual void Release(uint32_t cell) = 0;
	};

	/** 1 回の Update の予算(1 本にまとめる。§14.4)。 */
	struct StreamingBudget final
	{
		uint32_t maxPreparing{ 4 };          // 同時に準備するセルの数
		uint32_t maxActivations{ 4 };        // 1 回で公開するセルの数(最低 1)
		uint32_t maxDeactivations{ 8 };      // 1 回で外すセルの数(最低 1)
		double timeBudgetMs{ 2.0 };          // 公開・取り外しに使う時間。超えたら次の Update へ(最低 1 件は進める)
		float unloadMargin{ 16.0f };         // 要らなくなってから外すまでの余白(m。境界での出入りの繰り返しを防ぐ)
		float minClosingSpeed{ 1.0f };       // 到達までの時間の分母の下限(m/s。止まっている source は距離の順)
	};

	struct StreamingStats final
	{
		uint32_t cells[5]{};          // CellState ごとの数
		uint32_t pending{ 0 };        // 目標と今の状態が違うセルの数(Failed を除く)
		uint32_t activated{ 0 };      // この Update で公開した数
		uint32_t deactivated{ 0 };    // この Update で外した数
		uint32_t blockedSources{ 0 }; // 止める指定の source のうち、足元のセルが遅れているもの
	};

	/**
	* source → セルの目標 → 状態遷移(Unloaded → Preparing → Prepared → Active)。World を知らない(受け手が出し入れする)。
	* 決まりごと(§14.3 / §11.1):
	* - 準備の取り消しは結果を捨てるだけ(Release)。公開済みを外すのは Deactivate だけ
	* - 公開は Prepared からだけ・取り外しは Active からだけ。どの遷移も 1 回の Update の中で完結する(途中の段は無い)
	* - Failed は目標が Unloaded になるまでやり直さない(失敗し続けて回らない)
	* - Shutdown は全部を通常の順(Deactivate → Release)で戻す(終了専用の近道を作らない)
	*/
	class ZNWORLDPARTITION_API WorldStreamer final
	{
	public:
		/** manifest と handler は Shutdown まで生きていること。前の状態は Shutdown で戻してから呼ぶ。 */
		void Reset(const WorldPartitionManifest* manifest, CellContentHandler* handler);
		void SetSources(Span<const StreamingSource> sources);

		/** 目標を求め、予算の範囲で状態を進める。synchronous = true は予算を無視して目標まで全部進める(準備も待つ)。 */
		void Update(const StreamingBudget& budget, bool synchronous);
		/** 全部を Unloaded へ戻す(Active → Deactivate → Release、準備中 → Release)。 */
		void Shutdown();

		[[nodiscard]] uint32_t CellCount() const noexcept { return static_cast<uint32_t>(_cells.size()); }
		[[nodiscard]] CellState GetState(uint32_t cell) const noexcept { return _cells[cell].state; }
		[[nodiscard]] CellTargetState GetTarget(uint32_t cell) const noexcept { return _cells[cell].target; }
		[[nodiscard]] const StreamingStats& GetStats() const noexcept { return _stats; }
		/** 今の source(デバッグ表示・統計)。 */
		[[nodiscard]] Span<const StreamingSource> GetSources() const noexcept { return { _sources.data(), _sources.size() }; }

		/** 全セルが目標の状態に達している(Failed は達していない扱い)。 */
		[[nodiscard]] bool IsStreamingCompleted() const noexcept;
		/** region(水平)に重なる、gridMask の格子のセルが全部 Active(セルが 1 つも無ければ true)。 */
		[[nodiscard]] bool IsRegionActive(const Aabb& region, uint32_t gridMask = 0xFFFFFFFFu) const noexcept;
		/** source index の source が止められる(止める指定 + 足元の止める格子のセルが Active でない)。 */
		[[nodiscard]] bool IsSourceBlocked(uint32_t source) const noexcept;

	private:
		struct Cell final
		{
			CellState state{ CellState::Unloaded };
			CellTargetState target{ CellTargetState::Unloaded };
			int32_t priority{ (std::numeric_limits<int32_t>::min)() };
			float timeToReach{ 0.0f };
		};

		void ComputeTargets(const StreamingBudget& budget);
		void Advance(const StreamingBudget& budget, bool synchronous);
		void RefreshStats();

		const WorldPartitionManifest* _manifest{ nullptr };
		CellContentHandler* _handler{ nullptr };
		std::vector<Cell> _cells{};
		std::vector<StreamingSource> _sources{};
		StreamingStats _stats{};
	};
}
