#pragma once
#include <ZnPhysicsIntegration/PhysicsIntegrationApi.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr / PhysicsBulkLease / MeshCollisionRequest
#include <ZnMeshCook/CollisionPolicy.h>    // CollisionShapeKind
#include <ZnCore/Tasks/TaskSystem.h>       // TaskHandle
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	/**
	* 共有形状のキー(Collision.md §3-3 D6)。**スケールを含めない**(ScaledShape はボディ側)ので
	* Static/Kinematic/Dynamic・非一様スケール混在でも inner shape は 1 個。
	* collisionHash = product の物理データ内容ハッシュ = **世代キー**(凸包を作り直せば別エントリになり、
	* 旧エントリは参照が 0 になった時点で破棄される)。
	*/
	struct PhysicsShapeKey final
	{
		Guid source{};
		uint64_t collisionHash{ 0 };
		CollisionShapeKind kind{ CollisionShapeKind::None };

		[[nodiscard]] bool operator==(const PhysicsShapeKey&) const noexcept = default;
	};

	struct PhysicsShapeKeyHash final
	{
		[[nodiscard]] size_t operator()(const PhysicsShapeKey& key) const noexcept
		{
			size_t h{ std::hash<Guid>{}(key.source) };
			h ^= static_cast<size_t>(key.collisionHash) + 0x9E3779B9u + (h << 6) + (h >> 2);
			h ^= static_cast<size_t>(key.kind) + 0x9E3779B9u + (h << 6) + (h >> 2);
			return h;
		}
	};

	/** Acquire の答え。 */
	enum class PhysicsShapeState : uint8_t
	{
		Ready = 0, // shape が有効(即ボディを作れる)
		Building,  // ワーカーで構築中(Poll で Ready/Failed になる。結線層は pending へ)
		Failed,    // 構築失敗 or 世代不一致で破棄(結線層は再要求 = 新しい hash で Acquire し直す)
	};

	struct PhysicsShapeAcquire final
	{
		PhysicsShapeState state{ PhysicsShapeState::Failed };
		PhysicsShapeId shape{};
	};

	/**
	* メッシュ由来の Jolt 形状の共有キャッシュ(Collision.md §3-3)。参照カウント付き。
	*  - Acquire: キーが有れば参照 +1 で即返す(Ready/Building)。無ければ構築を始める。
	*    TaskSystem が有ればワーカー構築(物理 bulk は PhysicsBulkLease で evict 延期・Res は TResourcePtr でピン)、
	*    無ければ同期構築(テスト/ヘッドレス)。
	*  - Poll(ゲームスレッド): 完了した構築を AdoptShape で登録する。**完了時に mesh の現在の
	*    CollisionHash と key を照合**し、不一致(構築中に hot reload)なら結果を捨てて Failed にする(§3-3-a)。
	*  - Release: 参照 -1。0 になった Ready エントリは形状を破棄(Building 中は完了を待ってから破棄)。
	* ゲームスレッド専用(Poll/Acquire/Release)。ワーカーが触るのは job の中身だけ。
	*/
	class ZNPHYSICSINTEGRATION_API PhysicsShapeCache final
	{
	public:
		explicit PhysicsShapeCache(PhysicsWorld& physics, TaskSystem* tasks = nullptr);
		~PhysicsShapeCache(); // 構築中の job は完了を待ってから破棄(lease/ピンの解放順を保証)
		PhysicsShapeCache(const PhysicsShapeCache&) = delete;
		PhysicsShapeCache& operator=(const PhysicsShapeCache&) = delete;

		/** ワーカー構築の on/off(null = 同期構築)。切替はフレーム境界で。 */
		void SetTaskSystem(TaskSystem* tasks) noexcept { _tasks = tasks; }

		/**
		* 形状を取得(参照 +1)。mesh の CollisionData(request) が Ready であること(呼び出し側が確認済み)。
		* key.kind は解決後の種別、key.collisionHash は mesh.CollisionHash() を渡す。
		*/
		[[nodiscard]] PhysicsShapeAcquire Acquire(const PhysicsShapeKey& key, const ResStaticMesh& mesh,
			MeshCollisionRequest request);
		/** 参照 -1(未知のキーは no-op)。 */
		void Release(const PhysicsShapeKey& key);
		/** 完了した構築を登録する。Ready へ遷移したキーがあれば true(結線層が pending を再試行する合図)。 */
		bool Poll();
		/** 現在の状態(参照を増やさない)。未知のキーは Failed。 */
		[[nodiscard]] PhysicsShapeAcquire Query(const PhysicsShapeKey& key) const;

		//--- 統計(テスト/physics.report)---
		[[nodiscard]] uint32_t BuildCount() const noexcept { return _buildCount; }     // 構築を開始した回数
		[[nodiscard]] uint32_t DiscardCount() const noexcept { return _discardCount; } // 世代不一致で捨てた回数
		[[nodiscard]] uint32_t HitCount() const noexcept { return _hitCount; }         // 既存エントリへの Acquire
		[[nodiscard]] size_t EntryCount() const noexcept { return _entries.size(); }
		[[nodiscard]] size_t PendingCount() const noexcept;

	private:
		/** ワーカーとゲームスレッドが共有する構築ジョブ(shared_ptr で寿命共有)。 */
		struct BuildJob final
		{
			TResourcePtr<ResStaticMesh> mesh{}; // Res をピン(hot reload で旧世代が消えない)
			PhysicsBulkLease lease{};           // 物理 bulk の evict 延期
			MeshCollisionRequest request{ MeshCollisionRequest::AssetDefault };
			CollisionShapeKind kind{ CollisionShapeKind::None };
			PhysicsCookedShape result{};        // ワーカーが書く(完了後にゲームスレッドが読む)
			bool succeeded{ false };
		};
		struct Entry final
		{
			PhysicsShapeState state{ PhysicsShapeState::Building };
			PhysicsShapeId shape{};
			uint32_t refCount{ 0 };
			std::shared_ptr<BuildJob> job{};
			TaskHandle task{};
		};

		static void RunBuild(BuildJob& job);
		bool Adopt(const PhysicsShapeKey& key, Entry& entry);
		void DestroyEntry(Entry& entry);

		PhysicsWorld& _physics;
		TaskSystem* _tasks{ nullptr };
		std::unordered_map<PhysicsShapeKey, Entry, PhysicsShapeKeyHash> _entries{};
		uint32_t _buildCount{ 0 };
		uint32_t _discardCount{ 0 };
		uint32_t _hitCount{ 0 };
	};
}
