#pragma once
#include <ZnNavigationIntegration/NavigationIntegrationApi.h>
#include <ZnNavigation/NavMesh.h>
#include <ZnNavigation/NavMeshBuilder.h>
#include <ZnNavigation/NavigationTypes.h>
#include <ZnEngine/Entity/EntityHandle.h> // TryGetTrackedObstacleBox(テスト用の読み取り口)
#include <ZnEngine/Entity/WorldBindingSubsystem.h> // 基底(結線層の共通契約。障害物の追跡 = Bind / Unbind / 変更)
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class World;
	class TaskSystem;

	namespace nav
	{
		class NavGeometry;
	}

	/** World から集めた形の内訳(診断・ログ用)。 */
	struct NavGeometryStats final
	{
		uint32_t primitiveColliders{ 0 }; // Box / Sphere / Capsule(Sphere・Capsule は外接する箱で近似)
		uint32_t meshColliders{ 0 };      // 凸包 / トライメッシュ
		uint32_t terrainSectors{ 0 };
		uint32_t skippedDynamic{ 0 };     // RigidBody が Static でない(動くものはナビの形に入れない)
		uint32_t skippedQueryOnly{ 0 };   // クエリ専用(トリガー的)な形
		uint32_t skippedNotLoaded{ 0 };   // メッシュ・地形の物理データが未ロード
		uint32_t skippedByModifier{ 0 };  // NavModifierComponent で外したエンティティ
		uint32_t boundsVolumes{ 0 };      // NavMeshBoundsComponent の数(0 = 範囲の制限なし)
		uint32_t links{ 0 };              // NavLinkComponent
		uint32_t obstacles{ 0 };          // NavObstacleComponent
		uint32_t areaModifiers{ 0 };      // NavModifierComponent(area ≠ 0)
	};

	/** 歩く人の種類(大きさごとに別のナビメッシュを作る)。名前で引く。 */
	struct NavAgentType final
	{
		String name{};
		nav::NavBuildSettings settings{};
		/** エリアごとの通りにくさ(経路の長さに掛ける。0 = 既定の 1)。NavModifierComponent の area で塗った所に効く。 */
		std::array<float, 64> areaCosts{};
	};

	/**
	* World の衝突形状を集めてナビの入力にする(Docs/Design/Navigation.md N2)。
	* 入れるもの: Static なエンティティの ColliderComponent 派生(クエリ専用は除く)と、地形の物理高さ(穴は除く)。
	* 入れないもの: RigidBody が Kinematic / Dynamic のもの、NavModifierComponent(ignoreFromBuild)のエンティティ、
	* 物理データが未ロードのメッシュ・地形(stats に数える)。outBounds = NavMeshBoundsComponent の箱(無ければ空 = 制限なし)。
	* ゲームスレッドで呼ぶ(物理 bulk のリースを取って読む)。
	*/
	ZNNAVIGATIONINTEGRATION_API void CollectWorldNavGeometry(World& world, nav::NavGeometry& outGeometry, TArray<nav::NavBounds>& outBounds,
		NavGeometryStats& outStats);

	/**
	* World ごとのナビメッシュ(N2: 要求されたときに同期で作り直す。焼き込み・タイル単位の更新は N4)。
	* 歩く人の種類ごとに 1 枚ずつ持つ(既定は 1 種類 "Default" = CharacterController の既定の大きさ)。
	* 部分更新: RequestRebuild(箱)・障害物(NavObstacleComponent)が動いたとき → かかるタイルだけを別スレッド(TaskSystem)で
	* 作り直し、ゲームスレッドで差し替える(Update が 1 件ずつ進める。TaskSystem が無ければ同期)。
	* コンソール: `nav.build`(全 World を作り直す)/ `nav.draw 1`(先頭の種類の辺を描く。境界 = 橙・内部 = 緑)/
	* `nav.save <path>` / `nav.load <path>`(最後に登録された World = 遊んでいる World のナビを保存 / 読み込み)。
	*/
	class ZNNAVIGATIONINTEGRATION_API WorldNavigation final : public WorldBindingSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)

	public:
		WorldNavigation(World& world, TickScheduler* tickScheduler);
		~WorldNavigation() override;
		WorldNavigation(const WorldNavigation&) = delete;
		WorldNavigation& operator=(const WorldNavigation&) = delete;

		void Initialize(WorldSubsystemCollection& collection) override;
		void Deinitialize() override;

		static constexpr uint32_t kDefaultAgent{ 0 };

		/** 歩く人の種類を置き換える(作ったナビメッシュは捨てる)。空にはできない(空なら既定の 1 種類)。 */
		void SetAgentTypes(Span<const NavAgentType> agentTypes);
		[[nodiscard]] uint32_t GetAgentTypeCount() const noexcept { return static_cast<uint32_t>(_agents.size()); }
		[[nodiscard]] const NavAgentType& GetAgentType(uint32_t agent) const;
		/** 名前で種類を引く。無ければ false。 */
		bool FindAgentType(StringView name, uint32_t& outAgent) const;

		/** World の形から全種類のナビメッシュを作り直す(同期。形は 1 回だけ集める)。全種類が成功したら true。 */
		bool Rebuild();
		/** 直前の Rebuild のその種類の結果(エラーの理由・タイル数)。 */
		[[nodiscard]] const nav::NavMeshBuildResult& GetLastResult(uint32_t agent = kDefaultAgent) const;

		[[nodiscard]] const nav::NavMesh& GetNavMesh(uint32_t agent = kDefaultAgent) const;
		[[nodiscard]] bool HasNavMesh(uint32_t agent = kDefaultAgent) const noexcept;
		[[nodiscard]] const NavGeometryStats& GetLastStats() const noexcept { return _lastStats; }
		/** 追跡中の障害物の箱の数(Entity 単位 = 同じ Entity の 2 個目以降の NavObstacleComponent は数えない。統計/テスト用)。 */
		[[nodiscard]] size_t TrackedObstacleCount() const noexcept { return _obstacleBoxes.size(); }
		/** その Entity の追跡中の箱(基準 = 最後に作り直したときの箱。無ければ false。テスト用)。 */
		[[nodiscard]] bool TryGetTrackedObstacleBox(const EntityHandle id, nav::NavBounds& outBox) const
		{
			const auto it{ _obstacleBoxes.find(static_cast<uint64_t>(id)) };
			if (it == _obstacleBoxes.end())
			{
				return false;
			}
			outBox = it->second;
			return true;
		}

		/** ゲームスレッド用の経路クエリ(その種類のナビメッシュが無ければ status = Failed)。 */
		[[nodiscard]] nav::NavPath FindPath(const Vector3f& start, const Vector3f& end, uint32_t agent = kDefaultAgent) const;
		bool FindNearestPoint(const Vector3f& point, Vector3f& outPoint, uint32_t agent = kDefaultAgent) const;
		[[nodiscard]] nav::NavRaycastHit Raycast(const Vector3f& start, const Vector3f& end, uint32_t agent = kDefaultAgent) const;

		/** 部分更新を別スレッドで行う(null = 同期)。EngineLoop が初期化の後に入れる。 */
		void SetTaskSystem(TaskSystem* tasks) noexcept { _tasks = tasks; }

		/** この箱にかかるタイルを作り直すよう頼む(次の Update で始まる。ナビメッシュが 1 度も作られていなければ無視)。 */
		void RequestRebuild(const nav::NavBounds& area);

		/**
		* 毎フレーム(tick)。先頭が結線の同期点(ProcessBindRequests = 障害物の増減・移動を変更通知から受けて作り直しを頼む)。
		* その後、別スレッドの作り直しを始める / 終わったものを差し替える。
		*/
		void Update();

		/** 走っている部分更新の終わりを待って差し替える(テスト・終了時)。頼まれているものは続けて全部処理する。 */
		void FlushPendingRebuilds();
		[[nodiscard]] bool HasPendingRebuild() const noexcept;
		/**
		* 部分更新に失敗した箱が残っている(タイルのポリゴン上限・形が揃っていない〔未ロードの形がある・形が 1 つも無い〕ので差し替えなかった など。自動では繰り返さない =
		* 失敗し続けて回らない)。失敗したタイルは元のまま(差し替えに失敗したタイルも、確保を先に済ませてから外すので元へ戻る)。
		* 全体の作り直し(Rebuild)で消える。
		*/
		[[nodiscard]] bool HasFailedRebuild() const noexcept { return !_failedAreas.empty(); }

		/**
		* 全種類のナビメッシュをファイルへ書く / 読む(焼き込みの保存形式)。種類は名前で合わせ、**構築の設定が同じこと**を確かめる
		* (違えば失敗 = 大きさの違う種類のナビを使わない)。全種類を一時のナビへ読んで確かめてから入れ替える(途中で失敗したら何も変えない)。
		* 読んだ後は、保存したときの障害物の箱と今の障害物の箱にかかるタイルを作り直す(焼いたナビに今の障害物を反映し、古い穴を消す)。
		* 保存は、作り直しが残っている間(頼んだ・走っている・失敗した)は拒否する(ナビと障害物の箱の世代が揃わないため)。
		*/
		bool SaveToFile(StringView path) const;
		bool LoadFromFile(StringView path);

		/** 登録中の全 World のナビに対して fn(WorldNavigation&) を呼ぶ(コンソールコマンド用。ゲームスレッド)。 */
		template<typename F>
		static void ForEachInstance(F&& fn);

	protected:
		//--- 結線層の契約(WorldBindingSubsystem。障害物 = NavObstacleComponent を持つ Entity)---
		[[nodiscard]] bool IsRelevant(const EntityComponent& component) const override;
		/** 障害物の箱を基準に入れ、増えた分の作り直しを頼む(既にあれば動いたかを見る)。NavObstacle が無ければ NotNeeded。 */
		[[nodiscard]] BindResult Bind(EntityHandle id, Entity& entity) override;
		/** 消えた = 基準の箱にかかるタイルを作り直す。 */
		void Unbind(EntityHandle id) override;
		/** 姿勢・欄の変更 = 箱を取り直し、基準から閾値以上動いていれば基準 ∪ 今を作り直す(Live)。 */
		[[nodiscard]] ChangeAction OnBoundEntityChanged(EntityHandle id, Entity& entity, const EntityChangeRecord& change) override;

	private:
		struct PendingRebuild;

		void DrawDebug() const;
		/** 今の箱を基準と比べ、増えた / 閾値以上動いたなら作り直しを頼んで基準を進める(閾値未満なら基準は動かさない = 累積する)。 */
		void TrackObstacle(EntityHandle id, Entity& entity);
		/** 基準 = 今の箱(全体の作り直し / 読み込みの直後。「動いた」と数えない)。結線済みの集合だけを回す。 */
		void ResetObstacleBaseline();
		void StartPendingRebuild();
		void FinishPendingRebuild();
		void RefreshAgent(uint32_t agent);
		static void ForEachInstanceImpl(void (*visit)(WorldNavigation&, void*), void* context);

		/** 種類ごとのナビメッシュ(NavMesh は移動できないので unique_ptr で持つ)。 */
		struct AgentNavigation final
		{
			NavAgentType type{};
			std::unique_ptr<nav::NavMesh> navMesh{};
			std::unique_ptr<nav::NavMeshQuery> query{};
			nav::NavMeshBuildResult lastResult{};
			// デバッグ表示の辺は nav.draw のときだけ作る(部分更新のたびに全タイルを走査しない)。
			mutable TArray<Vector3f> boundaryEdges{};
			mutable TArray<Vector3f> innerEdges{};
			mutable bool edgesDirty{ true };
		};

		std::vector<AgentNavigation> _agents{};
		NavGeometryStats _lastStats{};
		TickFunction _tick{};
		TaskSystem* _tasks{ nullptr };
		std::vector<nav::NavBounds> _dirtyAreas{};
		std::vector<nav::NavBounds> _failedAreas{};
		std::unique_ptr<PendingRebuild> _pending{};
		// Entity raw → 最後に作り直した(またはナビを作った)ときの箱。比べる基準は「前のフレーム」ではなくこれ
		// (小刻みに動いても、累積で閾値を超えたら作り直す)。鍵の集合 = 結線済みの障害物 Entity(Bind で入り Unbind で消える)。
		std::unordered_map<uint64_t, nav::NavBounds> _obstacleBoxes{};
	};

	template<typename F>
	void WorldNavigation::ForEachInstance(F&& fn)
	{
		ForEachInstanceImpl([](WorldNavigation& navigation, void* context) { (*static_cast<F*>(context))(navigation); }, &fn);
	}
}
