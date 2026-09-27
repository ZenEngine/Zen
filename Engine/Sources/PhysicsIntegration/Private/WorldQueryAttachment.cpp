#include <ZnPhysicsIntegration/WorldQueryAttachment.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include "ColliderShapeDesc.h"
#include "CollisionProfileResolve.h" // プリセット名 → 衝突プロファイル(CollisionChannels.md)

#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/Cast.h>

#include <cmath>
#include <cstring>

namespace zen
{
	// WorldSubsystem の型キー用(フィールド登録なし=識別のみ)。ZenHeaderTool 管轄外(ZNCLASS ではない)ため手書き。
	ZEN_BEGIN_REFLECT_CLASS(WorldQueryAttachment)
	ZEN_END_REFLECT(WorldQueryAttachment)

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogWorldQuery, Info, All);

	namespace
	{
		/** 形状の出どころを 1 つの値に畳む(FNV-1a)。比較専用で、衝突しても作り直しが 1 回増えるだけ。 */
		struct SignatureHasher final
		{
			uint64_t value{ 14695981039346656037ull };

			void Bytes(const void* data, const size_t size) noexcept
			{
				const auto* bytes{ static_cast<const unsigned char*>(data) };
				for (size_t i{ 0 }; i < size; ++i)
				{
					value ^= bytes[i];
					value *= 1099511628211ull;
				}
			}
			void U64(const uint64_t v) noexcept { Bytes(&v, sizeof(v)); }
			void F32(const float v) noexcept { Bytes(&v, sizeof(v)); }
			void Vec(const Vector3f& v) noexcept { F32(v.GetX()); F32(v.GetY()); F32(v.GetZ()); }
			void Ptr(const void* p) noexcept { U64(reinterpret_cast<uintptr_t>(p)); }
		};

		[[nodiscard]] bool SameTransform(const WorldTransform& a, const WorldTransform& b) noexcept
		{
			return a.translation == b.translation && a.rotation == b.rotation && a.scale == b.scale;
		}

		[[nodiscard]] Vector3f AbsScale(const Vector3f& s) noexcept
		{
			return Vector3f{ std::fabs(s.GetX()), std::fabs(s.GetY()), std::fabs(s.GetZ()) };
		}

		/**
		* entity がクエリ対象になる形状源を持つか、持つなら現在の signature を返す。
		* 優先順は WorldPhysicsAttachment::BindEntity と同じ(明示 collider → 地形 → メッシュ内包)。
		* キャラクターコントローラは静的ジオメトリではないので対象外。
		*/
		[[nodiscard]] bool ComputeSignature(const World& owner, Entity& entity, const WorldTransform& world, uint64_t& outSignature)
		{
			SignatureHasher hash{};
			// 1. 明示 collider を**全部**畳む(Collision.md §3-5: 複数 collider = 1 エンティティの形状群)。
			//    MeshCollider は形状ソース(アセット世代)とモード、プリミティブは寸法。衝突プロファイル(解決後)も畳む
			//    = プリセット/チャネル/応答の変更、プロジェクト設定の到着で作り直される。
			bool anyCollider{ false };
			ForEachCollider(entity, [&](const ColliderComponent& collider)
			{
				anyCollider = true;
				hash.U64(collider.IsQueryOnly() ? 11u : 10u);
				const PhysicsCollisionProfile profile{ ResolveCollisionProfile(owner, collider.CollisionPreset(),
					collider.ObjectChannel(), collider.CollisionResponses()) };
				hash.U64(profile.objectChannel);
				hash.U64(profile.responses);
				if (const MeshColliderComponent* meshCollider{ Cast<const MeshColliderComponent>(&collider) })
				{
					const TResourcePtr<ResStaticMesh>* source{ ResolveMeshColliderSource(entity, *meshCollider) };
					const ResStaticMesh* mesh{ source != nullptr ? source->Get() : nullptr };
					hash.U64(3);
					hash.U64(static_cast<uint64_t>(meshCollider->Mode()));
					hash.Ptr(mesh); // 未ロード(null)は「未ロードという signature」。ロードで変わり作り直しになる
					hash.U64(mesh != nullptr ? mesh->CollisionHash() : 0u);
					// メッシュ形状はスケール適用前で共有し、スケールはインスタンス側(SetTransform で追従)。
					return;
				}
				PhysicsShapeDesc desc{};
				if (!BuildColliderShapeDesc(collider, world.scale, desc))
				{
					hash.U64(0); // 未知の派生(形状にならない)
					return;
				}
				hash.U64(1);
				hash.U64(static_cast<uint64_t>(desc.type));
				hash.Vec(desc.halfExtents);
				hash.F32(desc.radius);
				hash.F32(desc.halfHeight);
			});
			if (anyCollider)
			{
				outSignature = hash.value;
				return true;
			}
			if (const TerrainComponent* terrain{ entity.FindComponentByType<TerrainComponent>() })
			{
				const PhysicsCollisionProfile profile{ ResolveCollisionProfile(owner, terrain->CollisionPreset(),
					terrain->ObjectChannel(), terrain->CollisionResponses()) };
				hash.U64(profile.objectChannel);
				hash.U64(profile.responses);
				if (!terrain->IsCollisionEnabled() || !terrain->Terrain().GetResourceId().IsValid())
				{
					return false;
				}
				const ResTerrain* res{ terrain->Terrain().Get() };
				hash.U64(2);
				hash.Ptr(res); // 未ロード(null)は「未ロードという signature」。ロードで変わり作り直しになる
				hash.U64(res != nullptr && res->IsLoaded() ? res->PhysicsHeights().size() : 0u);
				outSignature = hash.value;
				return true;
			}
			// StaticMeshComponent 単独は対象外(明示コライダーがあるときだけ当たる。Collision.md D4)。
			return false;
		}
	}

	WorldQueryAttachment::WorldQueryAttachment(World& world, TaskSystem* tasks)
		: WorldSubsystem{ world }
		, _world{ world }
		, _tasks{ tasks }
	{
		_world.AddObserver(*this);
	}

	WorldQueryAttachment::~WorldQueryAttachment()
	{
		_world.RemoveObserver(*this);
		Deinitialize();
	}

	void WorldQueryAttachment::DeclareDependencies(WorldSubsystemDependencyBuilder& builder) const
	{
		builder.Required<WorldPhysicsAttachment>(); // 形状登録簿(PhysicsWorld)を共有する
	}

	void WorldQueryAttachment::Initialize(WorldSubsystemCollection& collection)
	{
		_physics = &collection.GetRequired<WorldPhysicsAttachment>();
		_shapes = std::make_unique<PhysicsShapeCache>(_physics->Physics(), _tasks);
		_scene = std::make_unique<PhysicsQueryScene>(_physics->Physics());
	}

	void WorldQueryAttachment::Deinitialize()
	{
		for (auto& [entityRaw, binding] : _bindings)
		{
			ReleaseBinding(binding);
		}
		_bindings.clear();
		_pendingCount = 0;
		_scene.reset();
		_shapes.reset(); // 構築中 job の完了を待つ(PhysicsWorld より先に死ぬ契約=登録順が後)
		_physics = nullptr;
	}

	void WorldQueryAttachment::ReleaseBinding(Binding& binding)
	{
		if (_scene != nullptr)
		{
			for (const PhysicsQueryInstanceId instance : binding.instances)
			{
				_scene->Remove(instance);
			}
		}
		binding.instances.clear();
		if (_physics != nullptr)
		{
			for (const PhysicsShapeId shape : binding.ownedShapes)
			{
				_physics->Physics().DestroyShape(shape); // インスタンスが持つ参照は生き続ける(既に Remove 済み)
			}
		}
		binding.ownedShapes.clear();
		if (_shapes != nullptr)
		{
			for (const PhysicsShapeKey& key : binding.shapeKeys)
			{
				_shapes->Release(key);
			}
		}
		binding.shapeKeys.clear();
		if (binding.pending)
		{
			binding.pending = false;
			--_pendingCount;
		}
	}

	void WorldQueryAttachment::Unbind(const uint64_t entityRaw)
	{
		const auto found{ _bindings.find(entityRaw) };
		if (found == _bindings.end())
		{
			return;
		}
		ReleaseBinding(found->second);
		_bindings.erase(found);
	}

	void WorldQueryAttachment::Bind(Entity& entity, const EntityHandle id, const WorldTransform& world,
		const uint32_t layers, Binding& binding)
	{
		const uint64_t raw{ static_cast<uint64_t>(id) };
		PhysicsWorld& store{ _physics->Physics() };

		// 1. 明示 collider を全部(プリミティブ = 寸法焼き込み・所有形状 / MeshCollider = 共有形状・スケールはインスタンス側)。
		//    StaticMeshComponent 単独は対象外(Collision.md D4)。
		bool anyCollider{ false };
		bool anyPending{ false };
		ForEachCollider(entity, [&](const ColliderComponent& collider)
		{
			anyCollider = true;
			const PhysicsCollisionProfile profile{ ResolveCollisionProfile(_world, collider.CollisionPreset(),
				collider.ObjectChannel(), collider.CollisionResponses()) };
			if (const MeshColliderComponent* meshCollider{ Cast<const MeshColliderComponent>(&collider) })
			{
				const TResourcePtr<ResStaticMesh>* source{ ResolveMeshColliderSource(entity, *meshCollider) };
				const ResStaticMesh* mesh{ source != nullptr ? source->Get() : nullptr };
				if (source == nullptr)
				{
					return; // メッシュ源が無い(結線層側が警告する)
				}
				if (mesh == nullptr)
				{
					anyPending = true; // 未ロード(ロードで signature が変わる)
					return;
				}
				const MeshCollisionRequest request{ meshCollider->Request() };
				const MeshCollisionQuery data{ mesh->CollisionData(request) };
				switch (data.state)
				{
				case CollisionDataState::NotLoaded:
					anyPending = true;
					return;
				case CollisionDataState::PolicyNone:
				case CollisionDataState::NoShapeData:
					return; // 当たらない設定/データ無し(この部品だけ抜ける)
				case CollisionDataState::Ready:
					break;
				}
				const PhysicsShapeKey key{ mesh->SourceGuid(), mesh->CollisionHash(), data.kind };
				const PhysicsShapeAcquire acquired{ _shapes->Acquire(key, *mesh, request) };
				switch (acquired.state)
				{
				case PhysicsShapeState::Building:
					_shapes->Release(key); // 次の Refresh で取り直す(参照を持ち越さない)
					anyPending = true;
					return;
				case PhysicsShapeState::Failed:
					_shapes->Release(key);
					return;
				case PhysicsShapeState::Ready:
					break;
				}
				binding.shapeKeys.push_back(key);
				binding.instances.push_back(_scene->Add(acquired.shape, world.translation, world.rotation,
					AbsScale(world.scale), raw, layers, profile));
				return;
			}
			PhysicsShapeDesc desc{};
			if (!BuildColliderShapeDesc(collider, world.scale, desc))
			{
				return; // 未知の派生
			}
			const PhysicsShapeId shape{ store.CreateShape(desc) };
			if (!shape.IsValid())
			{
				return;
			}
			binding.ownedShapes.push_back(shape);
			binding.instances.push_back(_scene->Add(shape, world.translation, world.rotation,
				Vector3f{ 1.0f, 1.0f, 1.0f }, raw, layers, profile));
		});
		if (anyCollider)
		{
			if (anyPending)
			{
				binding.pending = true;
				++_pendingCount;
			}
			else if (binding.instances.empty())
			{
				binding.failed = true; // 全部品が当たらない設定/データ無し(signature が変わるまで再試行しない)
			}
			return;
		}

		// 2. 地形(HeightField。セクタ = 1 形状。WorldPhysicsAttachment::TryBindTerrain と同じ切り方)。
		if (const TerrainComponent* terrainComponent{ entity.FindComponentByType<TerrainComponent>() })
		{
			const PhysicsCollisionProfile terrainProfile{ ResolveCollisionProfile(_world, terrainComponent->CollisionPreset(),
				terrainComponent->ObjectChannel(), terrainComponent->CollisionResponses()) };
			const ResTerrain* terrain{ terrainComponent->Terrain().Get() };
			if (terrain == nullptr || !terrain->IsLoaded())
			{
				binding.pending = true; // ロード後に signature が変わり作り直される
				++_pendingCount;
				return;
			}
			const Span<const float> heights{ terrain->PhysicsHeights() };
			const TerrainProduct& product{ *terrain->Product() };
			constexpr uint32_t n{ kTerrainSamplesPerNode };
			constexpr size_t kSamples{ static_cast<size_t>(n) * n };
			if (heights.empty())
			{
				binding.failed = true;
				return;
			}
			const float sectorSize{ product.sampleSpacing * kTerrainQuadsPerNode };
			size_t sector{ 0 };
			for (const TerrainNodeRecord& record : terrain->Nodes())
			{
				if (record.lod != 0)
				{
					continue;
				}
				if ((sector + 1) * kSamples > heights.size())
				{
					break;
				}
				PhysicsShapeDesc desc{};
				desc.type = PhysicsShapeType::HeightField;
				desc.heightSamples = heights.data() + sector * kSamples;
				desc.heightSampleCount = n;
				desc.heightOffset = Vector3f{
					product.originX + static_cast<float>(record.gridX) * sectorSize,
					product.originY,
					product.originZ + static_cast<float>(record.gridZ) * sectorSize };
				desc.heightScale = Vector3f{ product.sampleSpacing, 1.0f, product.sampleSpacing };
				++sector;
				const PhysicsShapeId shape{ store.CreateShape(desc) };
				if (!shape.IsValid())
				{
					continue;
				}
				binding.ownedShapes.push_back(shape);
				// 平行移動のみ(回転/スケールは無視。ボディ結線と同じ MVP 制約)。
				binding.instances.push_back(_scene->Add(shape, world.translation, Quaternion::Identity,
					Vector3f{ 1.0f, 1.0f, 1.0f }, raw, layers, terrainProfile));
			}
			if (binding.instances.empty())
			{
				binding.failed = true;
			}
			return;
		}

		// 3. それ以外は形状源なし(ComputeSignature が false を返すので通常ここへは来ない)。
		binding.failed = true;
	}

	void WorldQueryAttachment::Refresh()
	{
		if (_scene == nullptr)
		{
			return; // 未初期化(Initialize 前/Deinitialize 後)
		}
		(void)_shapes->Poll(); // ワーカー構築の完了を取り込む(同期構築なら no-op)

		for (auto& [entityRaw, binding] : _bindings)
		{
			binding.seen = false;
		}

		for (Entity& entity : _world.Entities())
		{
			const EntityHandle id{ entity.GetId() };
			const uint64_t raw{ static_cast<uint64_t>(id) };
			const WorldTransform world{ ComputeWorldTransform(_world, id) };
			uint64_t signature{ 0 };
			if (!ComputeSignature(_world, entity, world, signature))
			{
				continue; // 形状源なし(既存 binding は走査後に外れる)
			}
			const uint32_t layers{ entity.IsVisibleInHierarchy() ? kLayerVisible : kLayerHidden };

			Binding& binding{ _bindings[raw] };
			binding.seen = true;
			const bool needRebuild{ binding.signature != signature
				|| (binding.pending)
				|| (!binding.failed && binding.instances.empty()) };
			if (needRebuild)
			{
				ReleaseBinding(binding);
				binding.failed = false;
				binding.signature = signature;
				binding.lastWorld = world;
				binding.layers = layers;
				Bind(entity, id, world, layers, binding);
				continue;
			}
			if (!SameTransform(binding.lastWorld, world))
			{
				// メッシュ形状はスケールをインスタンスで持つので姿勢更新だけで追従する。プリミティブ/地形は
				// スケールを焼き込む(signature に含む)ため、ここに来るのは平行移動/回転の変化だけ。
				for (const PhysicsQueryInstanceId instance : binding.instances)
				{
					(void)_scene->SetTransform(instance, world.translation, world.rotation, AbsScale(world.scale));
				}
				binding.lastWorld = world;
			}
			if (binding.layers != layers)
			{
				for (const PhysicsQueryInstanceId instance : binding.instances)
				{
					(void)_scene->SetLayers(instance, layers);
				}
				binding.layers = layers;
			}
		}

		for (auto it{ _bindings.begin() }; it != _bindings.end();)
		{
			if (!it->second.seen)
			{
				ReleaseBinding(it->second);
				it = _bindings.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	bool WorldQueryAttachment::CastRay(const Vector3f& origin, const Vector3f& direction, const float maxDistance,
		const PhysicsQueryFilter& filter, PhysicsQueryHit& outHit)
	{
		Refresh();
		return _scene != nullptr && _scene->CastRay(origin, direction, maxDistance, filter, outHit);
	}

	bool WorldQueryAttachment::CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
		const Vector3f& direction, const float maxDistance, const PhysicsQueryFilter& filter, PhysicsQueryHit& outHit)
	{
		Refresh();
		return _scene != nullptr
			&& _scene->CastBox(halfExtents, position, rotation, direction, maxDistance, filter, outHit);
	}

	void WorldQueryAttachment::OnEntityDestroyed(const EntityHandle id, Entity& entity)
	{
		(void)entity;
		Unbind(static_cast<uint64_t>(id));
	}

	void WorldQueryAttachment::OnComponentRemoving(const EntityHandle id, Entity& entity, EntityComponent& component)
	{
		(void)entity;
		if (Cast<ColliderComponent>(&component) != nullptr || Cast<TerrainComponent>(&component) != nullptr
			|| Cast<StaticMeshComponent>(&component) != nullptr)
		{
			Unbind(static_cast<uint64_t>(id)); // 残りの形状源があれば次の Refresh で拾い直す
		}
	}
}
