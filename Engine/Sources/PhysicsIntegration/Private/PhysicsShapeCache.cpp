#include <ZnPhysicsIntegration/PhysicsShapeCache.h>
#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnCore/Logging/Log.h>
#include <vector>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPhysicsShapeCache, Info, All);

	PhysicsShapeCache::PhysicsShapeCache(PhysicsWorld& physics, TaskSystem* tasks)
		: _physics{ physics }
		, _tasks{ tasks }
	{
	}

	PhysicsShapeCache::~PhysicsShapeCache()
	{
		// 構築中の job はワーカーが lease/ピンを握っている。完了を待ってから破棄する
		// (待たずに消すと job だけが生き残り、Res の evict 延期が解けないまま残る)。
		for (auto& [key, entry] : _entries)
		{
			if (entry.task.IsValid())
			{
				entry.task.Wait();
			}
			DestroyEntry(entry);
		}
		_entries.clear();
	}

	void PhysicsShapeCache::RunBuild(BuildJob& job)
	{
		// ワーカー(または同期呼び出し)。lease が evict を止めているので span は有効。
		const MeshCollisionQuery data{ job.mesh->CollisionData(job.request) };
		if (!data.IsReady() || data.kind != job.kind)
		{
			job.succeeded = false;
			return;
		}
		PhysicsShapeDesc desc{};
		std::vector<Vector3f> positions{};
		std::vector<uint32_t> hullOffsets{};
		if (data.kind == CollisionShapeKind::Simple)
		{
			positions.reserve(data.points.size());
			for (const CollisionHullPoint& point : data.points)
			{
				positions.emplace_back(point.x, point.y, point.z);
			}
			// 範囲テーブル → 連結 offset 配列(サイズ hullCount+1。cook が連結順で焼く契約)。
			hullOffsets.reserve(data.hulls.size() + 1);
			for (const CollisionHullRange& range : data.hulls)
			{
				hullOffsets.push_back(range.pointOffset);
			}
			const CollisionHullRange& last{ data.hulls.back() };
			hullOffsets.push_back(last.pointOffset + last.pointCount);
			desc.type = PhysicsShapeType::ConvexHull;
			desc.points = positions.data();
			desc.pointCount = static_cast<uint32_t>(positions.size());
			if (data.hulls.size() > 1)
			{
				desc.hullOffsets = hullOffsets.data();
				desc.hullCount = static_cast<uint32_t>(data.hulls.size());
			}
		}
		else
		{
			positions.reserve(data.complexPositions.size());
			for (const CollisionHullPoint& point : data.complexPositions)
			{
				positions.emplace_back(point.x, point.y, point.z);
			}
			desc.type = PhysicsShapeType::Mesh;
			desc.points = positions.data();
			desc.pointCount = static_cast<uint32_t>(positions.size());
			desc.indices = data.complexIndices.data();
			desc.indexCount = static_cast<uint32_t>(data.complexIndices.size());
		}
		// スケール適用前で構築(共有 inner shape)。desc は非所有ビュー = 構築中にコピーされる。
		job.result = PhysicsWorld::CookShape(desc);
		job.succeeded = job.result.IsValid();
	}

	PhysicsShapeAcquire PhysicsShapeCache::Acquire(const PhysicsShapeKey& key, const ResStaticMesh& mesh,
		MeshCollisionRequest request)
	{
		if (const auto it{ _entries.find(key) }; it != _entries.end())
		{
			Entry& entry{ it->second };
			++entry.refCount;
			++_hitCount;
			return PhysicsShapeAcquire{ entry.state, entry.shape };
		}

		Entry entry{};
		entry.refCount = 1;
		entry.job = std::make_shared<BuildJob>();
		entry.job->mesh = TResourcePtr<ResStaticMesh>{ &mesh };
		entry.job->lease = mesh.AcquirePhysicsBulkLease();
		entry.job->request = request;
		entry.job->kind = key.kind;
		++_buildCount;

		if (_tasks != nullptr)
		{
			std::shared_ptr<BuildJob> job{ entry.job };
			entry.task = _tasks->Launch(TaskDesc{ .name = u8"PhysicsShapeBuild" },
				[job]() { RunBuild(*job); });
			entry.state = PhysicsShapeState::Building;
			const PhysicsShapeAcquire result{ entry.state, entry.shape };
			_entries.emplace(key, std::move(entry));
			return result;
		}

		// 同期構築(TaskSystem 無し=テスト/ヘッドレス)。
		RunBuild(*entry.job);
		(void)Adopt(key, entry);
		const PhysicsShapeAcquire result{ entry.state, entry.shape };
		_entries.emplace(key, std::move(entry));
		return result;
	}

	bool PhysicsShapeCache::Adopt(const PhysicsShapeKey& key, Entry& entry)
	{
		(void)key;
		std::shared_ptr<BuildJob> job{ std::move(entry.job) };
		entry.task = TaskHandle{};
		if (!job || !job->succeeded)
		{
			entry.state = PhysicsShapeState::Failed;
			ZEN_LOG(LogPhysicsShapeCache, Warning, u8"形状の構築に失敗(source={GuidLow:x} kind={Kind})",
				key.source.low, static_cast<uint32_t>(key.kind));
			return false;
		}
		entry.shape = _physics.AdoptShape(std::move(job->result));
		entry.state = entry.shape.IsValid() ? PhysicsShapeState::Ready : PhysicsShapeState::Failed;
		// job の破棄 = lease/ピンの解放(ここで初めて物理 bulk の evict が可能になる)。
		return entry.state == PhysicsShapeState::Ready;
	}

	bool PhysicsShapeCache::Poll()
	{
		bool anyReady{ false };
		for (auto it{ _entries.begin() }; it != _entries.end();)
		{
			Entry& entry{ it->second };
			if (entry.state == PhysicsShapeState::Building && entry.task.IsValid() && entry.task.IsComplete())
			{
				if (entry.refCount == 0)
				{
					// 構築中に全参照が離れた(hot reload で新 hash のキーへ移った等)= 結果は使わず捨てる
					// (Collision.md §3-3-a: 世代 = キー。旧世代の構築結果を登録しない)。
					++_discardCount;
					DestroyEntry(entry);
					it = _entries.erase(it);
					continue;
				}
				anyReady = Adopt(it->first, entry) || anyReady;
			}
			++it;
		}
		return anyReady;
	}

	void PhysicsShapeCache::Release(const PhysicsShapeKey& key)
	{
		const auto it{ _entries.find(key) };
		if (it == _entries.end())
		{
			return;
		}
		Entry& entry{ it->second };
		if (entry.refCount > 0)
		{
			--entry.refCount;
		}
		if (entry.refCount == 0 && entry.state != PhysicsShapeState::Building)
		{
			DestroyEntry(entry);
			_entries.erase(it);
		}
		// Building 中は Poll が完了を見て捨てる(ワーカーが job を握っている)。
	}

	PhysicsShapeAcquire PhysicsShapeCache::Query(const PhysicsShapeKey& key) const
	{
		const auto it{ _entries.find(key) };
		if (it == _entries.end())
		{
			return PhysicsShapeAcquire{};
		}
		return PhysicsShapeAcquire{ it->second.state, it->second.shape };
	}

	size_t PhysicsShapeCache::PendingCount() const noexcept
	{
		size_t count{ 0 };
		for (const auto& [key, entry] : _entries)
		{
			if (entry.state == PhysicsShapeState::Building)
			{
				++count;
			}
		}
		return count;
	}

	void PhysicsShapeCache::DestroyEntry(Entry& entry)
	{
		if (entry.shape.IsValid())
		{
			_physics.DestroyShape(entry.shape);
			entry.shape = PhysicsShapeId{};
		}
		entry.job.reset(); // lease/ピン解放
		entry.task = TaskHandle{};
	}
}

// この TU の静的登録子(ログカテゴリ)を消させないリンクアンカー。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(PhysicsIntegrationPhysicsShapeCache)
