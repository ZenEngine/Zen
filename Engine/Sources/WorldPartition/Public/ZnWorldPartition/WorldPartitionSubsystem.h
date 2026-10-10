#pragma once
#include <ZnWorldPartition/WorldStreamer.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Functional/InplaceFunction.h>

#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class ResourceManager;
}

namespace zen::wp
{
	/**
	* 静的ジオメトリの受け手(FastGeo 相当の経路。Docs/Design/WorldPartition.md §14.6)。描画・物理など、Entity を介さずに
	* 個体を登録する消費者が実装して WorldPartitionSubsystem へ登録する(Load の前に登録する)。
	* - PrepareCell はセルの準備の段で、使えるようになるまで毎回呼ばれる(資産の読み込みを待つ)。true = 準備済み
	* - AddCell はセルの公開で、RemoveCell は取り外しで呼ばれる。AddCell は PrepareCell が true を返した後だけ = 失敗しない。
	*   **「非表示で登録」は作らない**(表示 = 登録)
	* - ReleaseCell は準備の結果を捨てる(資産の保持を返す)。公開中には呼ばれない
	* - chunk はセルが Unloaded になるまで生きている(PrepareCell 〜 ReleaseCell の間は参照してよい)
	*/
	class ZNWORLDPARTITION_API IStaticGeometrySink
	{
	public:
		virtual ~IStaticGeometrySink() = default;
		[[nodiscard]] virtual const char8_t* SinkName() const noexcept = 0;
		[[nodiscard]] virtual bool PrepareCell(uint32_t, const StaticGeometryChunk&) { return true; }
		virtual void AddCell(uint32_t cell, const StaticGeometryChunk& chunk) = 0;
		virtual void RemoveCell(uint32_t cell) = 0;
		virtual void ReleaseCell(uint32_t) {}
	};
}

namespace zen
{
	using wp::Aabb;
	using wp::CellState;
	using wp::IStaticGeometrySink;
	using wp::StaticGeometryChunk;
	using wp::StreamingBudget;
	using wp::StreamingSource;
	using wp::WorldPartitionManifest;
	using wp::WorldStreamer;

	/**
	* World Partition のランタイム(World のサブシステム)。目録を受け取り、source から各セルの目標を決め、
	* セルの中身(エンティティの塊・静的ジオメトリの塊)を予算の範囲で World へ出し入れする。
	*
	* 使い方: Load(目録) → 毎フレーム Update(TickScheduler を渡せば FrameBegin で自分で回る)→ 終わりは Unload(または Deinitialize)。
	* source: ゲームが SetSources で渡す(渡している間はそれだけを使う)。渡していなければ既定の source(メインの描画カメラ。
	* SetViewSourceProvider = 合成ルートが注入)を 1 つ使う。速度は前のフレームの位置との差。
	* 完了の観測: IsStreamingCompleted / IsRegionActive / GetCellState(Operations と自動試験が内部を覗かずに待てる)。
	* 同期実行: `wp.Streaming.Synchronous 1` で毎回の Update が目標まで全部進める(切り分け・決定的な再現)。
	*/
	class ZNWORLDPARTITION_API WorldPartitionSubsystem final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		explicit WorldPartitionSubsystem(World& world, TickScheduler* tickScheduler = nullptr);
		~WorldPartitionSubsystem() override;

		void Deinitialize() override;

		/** 資源の解決に使う(エンティティの塊の spawn)。null なら spawn は資源を引かない(参照は Guid のまま入る)。 */
		void SetResourceManager(ResourceManager* resources) noexcept { _resources = resources; }

		/** 目録を採用する(前の目録は Unload の順で外す)。目録の格子が不正なら false。 */
		bool Load(WorldPartitionManifest manifest);
		/** 全セルを外し(通常の順)、目録を捨てる。World の終了でも同じ順を通る(終了専用の近道は無い)。 */
		void Unload();
		[[nodiscard]] bool IsLoaded() const noexcept { return _manifest != nullptr; }

		/** ゲームが source を渡す(以後はこれだけを使う)。空を渡すと既定の source(描画カメラ)へ戻る。 */
		void SetSources(Span<const StreamingSource> sources);
		/** 既定の source の位置を返す関数(合成ルートが注入。false = 今は無い)。 */
		using ViewSourceProvider = InplaceFunction<bool(Vector3f&), 32>;
		void SetViewSourceProvider(ViewSourceProvider provider) { _viewSource = std::move(provider); }
		void SetBudget(const StreamingBudget& budget) noexcept { _budget = budget; }
		/** 状態を進める(ゲームスレッド・描画の同期点の外。EngineLoop がフレームごとに呼ぶ)。 */
		void Update();
		/** 目標まで同期で進める(瞬間移動・読み込み画面・試験)。 */
		void FlushStreaming();

		/** 受け手を足す。目録を採用している間は足せない(準備の段を通っていないセルへ公開だけが届くため)= false。 */
		bool RegisterStaticGeometrySink(IStaticGeometrySink* sink);
		void UnregisterStaticGeometrySink(IStaticGeometrySink* sink);

		[[nodiscard]] const WorldPartitionManifest* GetManifest() const noexcept { return _manifest.get(); }
		[[nodiscard]] const WorldStreamer& GetStreamer() const noexcept { return _streamer; }
		[[nodiscard]] CellState GetCellState(uint32_t cell) const noexcept { return _streamer.GetState(cell); }
		[[nodiscard]] bool IsStreamingCompleted() const noexcept { return _manifest == nullptr || _streamer.IsStreamingCompleted(); }
		[[nodiscard]] bool IsRegionActive(const Aabb& region) const noexcept { return _streamer.IsRegionActive(region); }
		[[nodiscard]] bool IsSourceBlocked(uint32_t source) const noexcept { return _streamer.IsSourceBlocked(source); }
		/** セルが World に出している Entity(エンティティの塊のルート)。 */
		[[nodiscard]] const std::vector<EntityHandle>& GetCellEntities(uint32_t cell) const;
		/** 中身に静的ジオメトリがあるのに受け手が 1 つも無いまま公開したセルの数(黙って描かないことを数える)。 */
		[[nodiscard]] uint32_t GetStaticGeometryWithoutSink() const noexcept { return _staticWithoutSink; }

		/** セル単位の資産の統計(§15)。 */
		struct AssetStats final
		{
			uint32_t leasedAssets{ 0 };    // どれかのセルが借りている資産の数(依存の閉包を含む)
			uint32_t pendingUnloads{ 0 };  // 借り手が居なくなり、外すのを待っている資産の数
			uint64_t unloadedTotal{ 0 };   // これまでに外した資産の数
			uint32_t failedLoads{ 0 };     // 依存の読み込みに失敗したセルの数(セルは出す。欠けた資産は既定値で描く)
		};
		[[nodiscard]] AssetStats GetAssetStats() const noexcept;
		/** 外すのを待っている資産を、待ちのフレーム数に関係なく今すぐ評価する(試験・読み込み画面)。 */
		void FlushPendingUnloads();
		/**
		* 借り手が居なくなってから外すまでに待つ Update の回数(既定 2)。待つ理由: 取り外したセルの Entity の破棄(遅延)と、
		* そのフレームの描画の記録が、資産への参照を手放し終えてから外す(§15.3)。
		*/
		void SetUnloadDelayUpdates(uint32_t updates) noexcept { _unloadDelayUpdates = updates; }

	private:
		void Tick(float deltaSeconds);

		class Handler;
		friend class Handler;

		std::unique_ptr<WorldPartitionManifest> _manifest{};
		std::unique_ptr<Handler> _handler{};
		WorldStreamer _streamer{};
		StreamingBudget _budget{};
		ResourceManager* _resources{ nullptr };
		std::vector<IStaticGeometrySink*> _sinks{};
		std::vector<StreamingSource> _gameSources{};
		ViewSourceProvider _viewSource{};
		Vector3f _lastViewPosition{ 0.0f, 0.0f, 0.0f };
		bool _hasLastViewPosition{ false };
		TickFunction _tick{};
		std::vector<std::vector<EntityHandle>> _cellEntities{};
		// セル単位の資産(§15): セルごとの読み込み要求(根のピン)と借りた資産、資産ごとの借り手の数、外す候補。
		struct CellAssets final
		{
			ResourceLoadRequestPtr request{};
			std::vector<Guid> leased{};   // 依存 + その Hard 閉包(読み終えた時点で数える)
			bool counted{ false };
		};
		std::vector<CellAssets> _cellAssets{};
		std::unordered_map<Guid, uint32_t> _leases{};
		struct PendingUnload final
		{
			Guid id{};
			uint64_t readyAt{ 0 }; // この Update の回数以降に評価する
		};
		std::vector<PendingUnload> _pendingUnloads{};
		uint64_t _updateCount{ 0 };
		uint32_t _unloadDelayUpdates{ 2 };
		uint64_t _unloadedTotal{ 0 };
		uint32_t _failedAssetLoads{ 0 };
		void ProcessPendingUnloads(bool force);
		uint32_t _staticWithoutSink{ 0 };
	};
}
