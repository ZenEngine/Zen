#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include "ColliderShapeDesc.h" // collider → PhysicsShapeDesc(ボディ無しクエリと共有)
#include "CollisionProfileResolve.h" // プリセット名 → 衝突プロファイル(CollisionChannels.md)
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h> // IsGameplayOpen(ゲーム用シミュレーションの門)
#include <ZnEngine/Gameplay/WorldGameClock.h>    // WorldDeltaSeconds(ワールド時間。デバッグ Pause/Step)
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/PlacedInstancesComponent.h>
#include <ZnEngine/Assets/ResPlacedInstances.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnPlacementCook/PlacementGeometry.h> // UnpackSmallestThree
#include <ZnPlacementCook/PlacementTypes.h>    // PlacedInstanceFlags
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace zen
{
	// WorldSubsystem の型キー用(フィールド登録なし=識別のみ)。ZenHeaderTool 管轄外(ZNCLASS ではない)ため手書き。
	ZEN_BEGIN_REFLECT_CLASS(WorldPhysicsAttachment)
	ZEN_END_REFLECT(WorldPhysicsAttachment)

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPhysicsIntegration, Info, All);

	WorldPhysicsAttachment::WorldPhysicsAttachment(World& world, TickScheduler* tickScheduler,
		const Settings& settings)
		: WorldSubsystem{ world }
		, _world{ world }
		, _tickScheduler{ tickScheduler }
		, _settings{ settings }
	{
		_world.AddObserver(*this);
		if (_tickScheduler != nullptr)
		{
			// ゲームロジック(既定 priority 0。ScriptHost の Update 含む)の**後**に物理を進める。
			// 結線の完了(形状構築/ロード待ち)は常に進め、シミュレーションは play 中だけ。
			_fixedTick.BindLambda([this](const TickInfo& info)
				{
					// ゲーム用シミュレーションの門(GameSession の起動中・起動失敗)が閉じていれば進めない。
					// 進める量はワールド時間の delta(デバッグ Pause の止まったフレームは 0 = 繰り越し時間も増えない。
					// Step のフレームは Step 幅。Docs/Design/PlayPause.md §8)。時計の無い World は実時間の dt。
					if (_playing && IsGameplayOpen(_world))
					{
						Step(WorldDeltaSeconds(_world, info.deltaSeconds));
					}
					else
					{
						PollBindings();
					}
				});
			_fixedTick.SetGroup(TickGroup::Update);
			_fixedTick.SetPriority(100);
			_fixedTick.SetDebugName(u8"PhysicsFixedStep");
			_tickScheduler->Register(_fixedTick);
		}
	}

	WorldPhysicsAttachment::~WorldPhysicsAttachment()
	{
		// tick は TickFunction の RAII が解除する。observer は World より先に外す契約。
		_world.RemoveObserver(*this);
		_characters.clear(); // PhysicsCharacter は _physics より先に破棄する契約
		for (const auto& [entityRaw, binding] : _bindings)
		{
			_physics.DestroyBody(binding.body);
			_physics.DestroyBody(binding.queryBody);
		}
		_bindings.clear();
		for (auto& [entityRaw, placed] : _placedBodies)
		{
			for (const PhysicsBodyId body : placed.bodies)
			{
				_physics.DestroyBody(body);
			}
			for (const PhysicsShapeKey& key : placed.shapeKeys)
			{
				_shapes.Release(key);
			}
		}
		_placedBodies.clear();
		for (const auto& [entityRaw, bodies] : _terrainBodies)
		{
			for (const PhysicsBodyId body : bodies)
			{
				_physics.DestroyBody(body);
			}
		}
		_terrainBodies.clear();
		_terrainBoundSources.clear();
	}

	void WorldPhysicsAttachment::BindEntity(Entity& entity, EntityHandle id)
	{
		UnbindEntity(id); // 再結線(collider/controller 値変更の反映経路を兼ねる)

		// キャラクターコントローラ優先(剛体系と排他。collider は無視する)。
		if (const CharacterControllerComponent* controller{
			entity.FindComponentByType<CharacterControllerComponent>() })
		{
			const WorldTransform world{ ComputeWorldTransform(_world, id) };
			PhysicsCharacterDesc desc{};
			desc.radius = controller->GetRadius();
			desc.halfHeight = controller->GetHalfHeight();
			desc.maxSlopeDegrees = controller->GetMaxSlopeDegrees();
			desc.massKg = controller->GetMassKg();
			desc.position = world.translation;
			desc.profile = ResolveCollisionProfile(_world, controller->CollisionPreset(), controller->ObjectChannel(),
				controller->CollisionResponses());
			CharacterBinding binding{};
			binding.character = std::make_unique<PhysicsCharacter>(_physics, desc);
			_characters.emplace(static_cast<uint64_t>(id), std::move(binding));
			return;
		}

		// 明示 collider があればそれが全て(solid/query の複合)。無ければ地形。StaticMesh 単独は当たらない(D4)。
		bool anyCollider{ false };
		ForEachCollider(entity, [&anyCollider](const ColliderComponent&) { anyCollider = true; });
		if (anyCollider)
		{
			(void)TryBindColliders(entity, id);
			return;
		}
		(void)TryBindTerrain(entity, id);
		(void)TryBindPlacedInstances(entity, id); // 地形と同じ entity に載る想定(併存可)
	}

	EntityHandle WorldPhysicsAttachment::FindEntityByBody(const PhysicsBodyId body) const noexcept
	{
		if (!body.IsValid())
		{
			return EntityHandle{};
		}
		for (const auto& [raw, binding] : _bindings)
		{
			if (binding.body == body || binding.queryBody == body)
			{
				return EntityHandle{ raw };
			}
		}
		for (const auto& [raw, bodies] : _terrainBodies)
		{
			for (const PhysicsBodyId sector : bodies)
			{
				if (sector == body)
				{
					return EntityHandle{ raw };
				}
			}
		}
		for (const auto& [raw, placed] : _placedBodies)
		{
			for (const PhysicsBodyId instance : placed.bodies)
			{
				if (instance == body)
				{
					return EntityHandle{ raw };
				}
			}
		}
		return EntityHandle{};
	}

	bool WorldPhysicsAttachment::TryBindColliders(Entity& entity, EntityHandle id)
	{
		const uint64_t raw{ static_cast<uint64_t>(id) };
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const Vector3f absScale{ std::fabs(world.scale.GetX()), std::fabs(world.scale.GetY()),
			std::fabs(world.scale.GetZ()) };

		PhysicsMotionType motionType{ PhysicsMotionType::Static };
		PhysicsBodyDesc desc{};
		if (const RigidBodyComponent* rigidBody{ entity.FindComponentByType<RigidBodyComponent>() })
		{
			switch (rigidBody->GetMotionType())
			{
			case PhysicsBodyMotion::Static:    motionType = PhysicsMotionType::Static; break;
			case PhysicsBodyMotion::Kinematic: motionType = PhysicsMotionType::Kinematic; break;
			case PhysicsBodyMotion::Dynamic:   motionType = PhysicsMotionType::Dynamic; break;
			}
			desc.massKg = rigidBody->GetMassKg();
			desc.friction = rigidBody->GetFriction();
			desc.restitution = rigidBody->GetRestitution();
		}
		// RigidBodyComponent 無し = Static コライダー(地形・床)。

		std::vector<PhysicsCompoundPart> solid{};
		std::vector<PhysicsCompoundPart> query{};
		std::vector<PhysicsShapeKey> keys{}; // この結線で取った共有形状の参照(成功なら binding へ、失敗/pending なら返す)
		bool pending{ false };
		// 衝突プロファイルはボディ単位(Jolt の ObjectLayer)。同じボディに入る collider 群は**最初の部品**の設定に従う
		// (UE も 1 プリミティブ = 1 プロファイル。部品ごとに分けたければ queryOnly か別エンティティ)。
		std::optional<PhysicsCollisionProfile> solidProfile{};
		std::optional<PhysicsCollisionProfile> queryProfile{};
		ForEachCollider(entity, [&](const ColliderComponent& collider)
		{
			if (pending)
			{
				return;
			}
			std::vector<PhysicsCompoundPart>& parts{ collider.IsQueryOnly() ? query : solid };
			std::optional<PhysicsCollisionProfile>& profile{ collider.IsQueryOnly() ? queryProfile : solidProfile };
			if (!profile)
			{
				profile = ResolveCollisionProfile(_world, collider.CollisionPreset(), collider.ObjectChannel(),
					collider.CollisionResponses());
			}
			if (const MeshColliderComponent* meshCollider{ Cast<const MeshColliderComponent>(&collider) })
			{
				const TResourcePtr<ResStaticMesh>* source{ ResolveMeshColliderSource(entity, *meshCollider) };
				if (source == nullptr)
				{
					ZEN_LOG(LogPhysicsIntegration, Warning,
						u8"MeshCollider: 形状ソースが無い(_shapeSource 無効かつ StaticMeshComponent なし)。結線しません(entity={Id})",
						raw);
					return;
				}
				const ResStaticMesh* mesh{ source->Get() };
				if (mesh == nullptr)
				{
					pending = true; // 未解決(lazy 解決前)。Step() 冒頭で再試行
					return;
				}
				const MeshCollisionRequest request{ meshCollider->Request() };
				const MeshCollisionQuery data{ mesh->CollisionData(request) };
				switch (data.state)
				{
				case CollisionDataState::NotLoaded:
					pending = true; // 物理 bulk 未常駐
					return;
				case CollisionDataState::PolicyNone:
					return; // 当てない(この部品だけ抜ける)
				case CollisionDataState::NoShapeData:
					return; // 明示 Simple/Complex なのにデータ無し(cook 警告済み。黙って別種別へ倒さない)
				case CollisionDataState::Ready:
					break;
				}
				if (data.kind == CollisionShapeKind::Complex && motionType != PhysicsMotionType::Static)
				{
					ZEN_LOG(LogPhysicsIntegration, Warning,
						u8"MeshCollider: トライメッシュ(Complex)は Static 専用です。Kinematic/Dynamic は凸包を使ってください(entity={Id})",
						raw);
					return;
				}
				// 共有形状(Collision.md D6)。key = Guid × 物理データ内容ハッシュ(世代)× 種別。スケールは含めない。
				const PhysicsShapeKey key{ mesh->SourceGuid(), mesh->CollisionHash(), data.kind };
				const PhysicsShapeAcquire acquired{ _shapes.Acquire(key, *mesh, request) };
				switch (acquired.state)
				{
				case PhysicsShapeState::Building:
					keys.push_back(key); // 参照は握ったまま pending(Retry が持ち越す)
					pending = true;
					return;
				case PhysicsShapeState::Failed:
					_shapes.Release(key);
					return;
				case PhysicsShapeState::Ready:
					break;
				}
				keys.push_back(key);
				PhysicsCompoundPart part{};
				part.shape = acquired.shape;
				part.scale = absScale;
				parts.push_back(part);
				return;
			}
			PhysicsCompoundPart part{};
			if (!BuildColliderShapeDesc(collider, world.scale, part.primitive))
			{
				return; // 未知の collider 派生(この部品だけ抜ける)
			}
			parts.push_back(part); // プリミティブは寸法焼き込み済み(scale = 1)
		});

		if (pending)
		{
			// 参照を持ち越して pending(Retry で Building が解けたら再結線。Unbind で Release)。
			if (!keys.empty())
			{
				std::vector<PhysicsShapeKey>& held{ _pendingShapeKeys[raw] };
				held.insert(held.end(), keys.begin(), keys.end());
			}
			_pendingMeshBindings.insert(raw);
			return false;
		}

		BodyBinding binding{};
		binding.dynamic = motionType == PhysicsMotionType::Dynamic;
		binding.shapeKeys = std::move(keys);
		if (!solid.empty())
		{
			desc.motionType = motionType;
			desc.position = world.translation;
			desc.rotation = world.rotation;
			desc.sensor = false;
			desc.profile = solidProfile.value_or(PhysicsCollisionProfile{});
			binding.body = _physics.CreateBody(Span<const PhysicsCompoundPart>{ solid.data(), solid.size() }, desc);
		}
		if (!query.empty())
		{
			// Query ボディは押し返さない Sensor。Dynamic エンティティでは solid に追従させる(書き戻し時に SetBodyTransform)
			// ため Kinematic、それ以外は Static。
			PhysicsBodyDesc queryDesc{ desc };
			queryDesc.motionType = motionType == PhysicsMotionType::Static ? PhysicsMotionType::Static
				: PhysicsMotionType::Kinematic;
			queryDesc.massKg = 0.0f;
			queryDesc.position = world.translation;
			queryDesc.rotation = world.rotation;
			queryDesc.sensor = true;
			queryDesc.profile = queryProfile.value_or(PhysicsCollisionProfile{});
			binding.queryBody = _physics.CreateBody(Span<const PhysicsCompoundPart>{ query.data(), query.size() }, queryDesc);
		}
		if (!binding.body.IsValid() && !binding.queryBody.IsValid())
		{
			for (const PhysicsShapeKey& key : binding.shapeKeys)
			{
				_shapes.Release(key);
			}
			return false; // 当たる部品が無い(全部 PolicyNone 等)
		}
		_bindings.emplace(raw, std::move(binding));
		return true;
	}

	bool WorldPhysicsAttachment::TryBindTerrain(Entity& entity, EntityHandle id)
	{
		const TerrainComponent* terrainComponent{ entity.FindComponentByType<TerrainComponent>() };
		if (terrainComponent == nullptr || !terrainComponent->IsCollisionEnabled()
			|| !terrainComponent->Terrain().GetResourceId().IsValid())
		{
			return false;
		}
		const ResTerrain* terrain{ terrainComponent->Terrain().Get() };
		if (terrain == nullptr || !terrain->IsLoaded())
		{
			// 地形だけを再試行する(エンティティ丸ごと再結線すると、同じ entity の配置 Body を毎 poll 組み直す)。
			_pendingTerrainBindings.insert(static_cast<uint64_t>(id));
			return false;
		}
		const Span<const float> heights{ terrain->PhysicsHeights() };
		const TerrainProduct& product{ *terrain->Product() };
		constexpr uint32_t n{ kTerrainSamplesPerNode };
		constexpr size_t kSamples{ static_cast<size_t>(n) * n };
		if (heights.empty())
		{
			return false;
		}
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const float sectorSize{ product.sampleSpacing * kTerrainQuadsPerNode };

		// physics bulk = lod==0 の record 採番順(z 外側 x 内側)に 257² 連結。
		// bodies[sector] = そのセクタの Body(生成失敗は無効 id のまま枠を残す = 添字とセクタ採番順を一致させる)。
		std::vector<PhysicsBodyId> bodies{};
		uint32_t created{ 0 };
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
			PhysicsBodyDesc desc{};
			desc.shape.type = PhysicsShapeType::HeightField;
			desc.shape.heightSamples = heights.data() + sector * kSamples;
			desc.shape.heightSampleCount = n;
			desc.shape.heightOffset = Vector3f{
				product.originX + static_cast<float>(record.gridX) * sectorSize,
				product.originY,
				product.originZ + static_cast<float>(record.gridZ) * sectorSize };
			desc.shape.heightScale = Vector3f{ product.sampleSpacing, 1.0f, product.sampleSpacing };
			desc.motionType = PhysicsMotionType::Static;
			desc.position = world.translation; // MVP: 平行移動のみ(回転/スケールは無視)
			desc.profile = ResolveCollisionProfile(_world, terrainComponent->CollisionPreset(),
				terrainComponent->ObjectChannel(), terrainComponent->CollisionResponses());
			desc.rotation = Quaternion::Identity;
			const PhysicsBodyId body{ _physics.CreateBody(desc) };
			if (body.IsValid())
			{
				++created;
			}
			else
			{
				ZEN_LOG(LogPhysicsIntegration, Warning, u8"Terrain セクタ {Sector} の HeightField Body を作れませんでした(entity={Id})",
					static_cast<uint32_t>(sector), static_cast<uint64_t>(id));
			}
			bodies.push_back(body);
			++sector;
		}
		if (bodies.empty())
		{
			return false;
		}
		ZEN_LOG(LogPhysicsIntegration, Info, u8"Terrain コリジョンを結線: entity={Id} sectors={Count} created={Created}",
			static_cast<uint64_t>(id), static_cast<uint32_t>(bodies.size()), created);
		// 全セクタ失敗でも枠は残す(編集後の RebuildTerrainSector が作り直せる)。
		_terrainBodies.insert_or_assign(static_cast<uint64_t>(id), std::move(bodies));
		_terrainBoundSources.insert_or_assign(static_cast<uint64_t>(id), TerrainBindingSource{ terrain, terrain->Generation() });
		return created > 0;
	}

	bool WorldPhysicsAttachment::RebuildTerrainSector(const EntityHandle id, const uint32_t sectorOrdinal)
	{
		const auto found{ _terrainBodies.find(static_cast<uint64_t>(id)) };
		Entity* entity{ _world.GetEntity(id) };
		if (found == _terrainBodies.end() || entity == nullptr || sectorOrdinal >= found->second.size())
		{
			return false;
		}
		const TerrainComponent* terrainComponent{ entity->FindComponentByType<TerrainComponent>() };
		const ResTerrain* terrain{ terrainComponent != nullptr ? terrainComponent->Terrain().Get() : nullptr };
		if (terrain == nullptr || !terrain->IsLoaded())
		{
			return false;
		}
		const Span<const float> heights{ terrain->PhysicsHeights() };
		constexpr uint32_t n{ kTerrainSamplesPerNode };
		constexpr size_t kSamples{ static_cast<size_t>(n) * n };
		if ((static_cast<size_t>(sectorOrdinal) + 1) * kSamples > heights.size())
		{
			return false;
		}
		// sectorOrdinal → record(lod==0 の採番順)。
		const TerrainNodeRecord* record{ nullptr };
		uint32_t ordinal{ 0 };
		for (const TerrainNodeRecord& r : terrain->Nodes())
		{
			if (r.lod != 0) continue;
			if (ordinal == sectorOrdinal) { record = &r; break; }
			++ordinal;
		}
		if (record == nullptr)
		{
			return false;
		}
		const TerrainProduct& product{ *terrain->Product() };
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const float sectorSize{ product.sampleSpacing * kTerrainQuadsPerNode };
		PhysicsBodyDesc desc{};
		desc.shape.type = PhysicsShapeType::HeightField;
		desc.shape.heightSamples = heights.data() + static_cast<size_t>(sectorOrdinal) * kSamples;
		desc.shape.heightSampleCount = n;
		desc.shape.heightOffset = Vector3f{
			product.originX + static_cast<float>(record->gridX) * sectorSize,
			product.originY,
			product.originZ + static_cast<float>(record->gridZ) * sectorSize };
		desc.shape.heightScale = Vector3f{ product.sampleSpacing, 1.0f, product.sampleSpacing };
		desc.motionType = PhysicsMotionType::Static;
		desc.position = world.translation;
		desc.profile = ResolveCollisionProfile(_world, terrainComponent->CollisionPreset(),
			terrainComponent->ObjectChannel(), terrainComponent->CollisionResponses());
		desc.rotation = Quaternion::Identity;
		// 枠が無効(初回結線で生成失敗)でも、ここで新規に作る。
		PhysicsBodyId& slot{ found->second[sectorOrdinal] };
		if (slot.IsValid())
		{
			_physics.DestroyBody(slot);
			slot = PhysicsBodyId{};
		}
		slot = _physics.CreateBody(desc);
		return slot.IsValid();
	}

	size_t WorldPhysicsAttachment::PlacedBodyCount() const noexcept
	{
		size_t count{ 0 };
		for (const auto& [entityRaw, placed] : _placedBodies)
		{
			count += placed.bodies.size();
		}
		return count;
	}

	bool WorldPhysicsAttachment::TryBindPlacedInstances(Entity& entity, EntityHandle id)
	{
		const PlacedInstancesComponent* component{ entity.FindComponentByType<PlacedInstancesComponent>() };
		if (component == nullptr || !component->CollisionEnabled() || !component->Placed().GetResourceId().IsValid() || _resources == nullptr)
		{
			return false;
		}
		const uint64_t raw{ static_cast<uint64_t>(id) };
		// product(binder が要求したロードを観測するだけ。未ロードなら pending)。
		TResourcePtr<ResPlacedInstances> placed{ _resources->TryGet<ResPlacedInstances>(ResourceId{ component->Placed().GetResourceId() }, LoadPolicy::SelfOnly) };
		const ResPlacedInstances* product{ placed ? placed.Get() : component->Placed().Get() };
		if (product == nullptr || !product->IsLoaded())
		{
			_pendingPlacedBindings.insert(raw); // 配置だけを間隔付きで再試行(地形 Body は触らない)
			return false;
		}
		const Span<const PlacementTypeRecord> types{ product->Types() };
		// 型ごとの共有形状(collision=Static の型だけ)。
		std::vector<PhysicsShapeId> shapes(types.size());
		std::vector<bool> wanted(types.size(), false);
		std::vector<PhysicsShapeKey> keys{};
		bool pending{ false };
		for (uint32_t t = 0; t < types.size() && !pending; ++t)
		{
			if ((types[t].flags & 2u) == 0 || !types[t].meshGuid.IsValid())
			{
				continue;
			}
			const TResourcePtr<ResStaticMesh> mesh{ _resources->TryGet<ResStaticMesh>(ResourceId{ types[t].meshGuid }, LoadPolicy::SelfOnly) };
			if (!mesh)
			{
				pending = true;
				break;
			}
			const MeshCollisionQuery data{ mesh->CollisionData(MeshCollisionRequest::AssetDefault) };
			if (data.state == CollisionDataState::NotLoaded)
			{
				pending = true;
				break;
			}
			if (data.state != CollisionDataState::Ready)
			{
				continue; // 当てない型(PolicyNone / データ無し)
			}
			const PhysicsShapeKey key{ mesh->SourceGuid(), mesh->CollisionHash(), data.kind };
			const PhysicsShapeAcquire acquired{ _shapes.Acquire(key, *mesh, MeshCollisionRequest::AssetDefault) };
			switch (acquired.state)
			{
			case PhysicsShapeState::Building:
				keys.push_back(key);
				pending = true;
				break;
			case PhysicsShapeState::Failed:
				_shapes.Release(key);
				break;
			case PhysicsShapeState::Ready:
				keys.push_back(key);
				shapes[t] = acquired.shape;
				wanted[t] = true;
				break;
			}
		}
		if (pending)
		{
			if (!keys.empty())
			{
				std::vector<PhysicsShapeKey>& held{ _pendingPlacedShapeKeys[raw] };
				held.insert(held.end(), keys.begin(), keys.end());
			}
			_pendingPlacedBindings.insert(raw);
			return false;
		}
		bool any{ false };
		for (uint32_t t = 0; t < types.size(); ++t)
		{
			any = any || wanted[t];
		}
		if (!any)
		{
			for (const PhysicsShapeKey& key : keys)
			{
				_shapes.Release(key);
			}
			// 当たる型が無くても product の実体/世代は覚えておく(再ロードで衝突型が増えたら ValidatePlacedProducts が結線し直す)。
			PlacedBinding empty{};
			empty.product = product;
			empty.generation = product->Generation();
			_placedBodies.insert_or_assign(raw, std::move(empty));
			return false;
		}
		// 個体 → Static Body(位置 = 地形原点 + entity 平行移動 + 量子化位置、回転 = smallest-three、スケール = f16)。
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const PlacementProduct& root{ *product->Product() };
		const Vector3f origin{ root.originX + world.translation.GetX(), root.originY + world.translation.GetY(), root.originZ + world.translation.GetZ() };
		PlacedBinding binding{};
		binding.shapeKeys = std::move(keys);
		binding.product = product;
		binding.generation = product->Generation();
		uint32_t rejected{ 0 };
		std::vector<PlacedInstanceProduct> instances{};
		const Span<const PlacementSectorRecord> sectors{ product->Sectors() };
		for (uint32_t s = 0; s < sectors.size(); ++s)
		{
			if (sectors[s].instanceCount == 0 || !product->ReadSectorInstances(s, instances))
			{
				continue;
			}
			for (const PlacedInstanceProduct& inst : instances)
			{
				if (inst.type >= types.size() || !wanted[inst.type])
				{
					continue;
				}
				const PlacedInstanceDecoded decoded{ DecodePlacedInstance(sectors[s], inst, root.sectorSize) };
				// 退化/非有限のスケール・位置は Jolt の形状/Body 生成で assert・NaN 伝播を起こすので登録しない。
				constexpr float kMinScale{ 1.0e-4f };
				const float px{ origin.GetX() + decoded.x }, py{ origin.GetY() + decoded.y }, pz{ origin.GetZ() + decoded.z };
				if (!std::isfinite(decoded.scale) || decoded.scale <= kMinScale
					|| !std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz))
				{
					++rejected;
					continue;
				}
				// smallest-three(10bit 固定小数)→ float。Jolt は単位四元数を要求するので float で正規化し直す。
				const FixedQuat q{ UnpackSmallestThree(inst.rotation) };
				constexpr float kInv{ 1.0f / 65536.0f };
				float qx{ static_cast<float>(q.x) * kInv }, qy{ static_cast<float>(q.y) * kInv }, qz{ static_cast<float>(q.z) * kInv }, qw{ static_cast<float>(q.w) * kInv };
				const float len{ std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw) };
				if (len > 1.0e-6f)
				{
					qx /= len; qy /= len; qz /= len; qw /= len;
				}
				else
				{
					qx = 0.0f; qy = 0.0f; qz = 0.0f; qw = 1.0f;
				}
				PhysicsBodyDesc desc{};
				desc.motionType = PhysicsMotionType::Static;
				desc.position = Vector3f{ px, py, pz };
				desc.rotation = Quaternion{ qx, qy, qz, qw };
				const PhysicsBodyId body{ _physics.CreateBody(shapes[inst.type], Vector3f{ decoded.scale, decoded.scale, decoded.scale }, desc) };
				if (body.IsValid())
				{
					binding.bodies.push_back(body);
				}
			}
		}
		ZEN_LOG(LogPhysicsIntegration, Info, u8"焼き込み配置の衝突体を結線: entity={Id} bodies={Count} rejected={Rejected}",
			raw, static_cast<uint32_t>(binding.bodies.size()), rejected);
		_placedBodies.insert_or_assign(raw, std::move(binding));
		return true;
	}

	void WorldPhysicsAttachment::RetryPendingMeshBindings()
	{
		if (_pendingMeshBindings.empty())
		{
			return;
		}
		// BindEntity が再 insert しうるので、いったん引き取ってから回す。
		std::unordered_set<uint64_t> pending{ std::move(_pendingMeshBindings) };
		_pendingMeshBindings.clear();
		for (const uint64_t raw : pending)
		{
			const EntityHandle id{ raw };
			// 形状構築待ちの参照は、再結線の Unbind で手放さず**持ち越す**(手放すと参照 0 → 破棄 → 再構築の
			// 空回りになる)。構築中なら待ち続け、完了していれば BindEntity の Acquire が既存エントリに当たる。
			std::vector<PhysicsShapeKey> carried{};
			if (const auto keyIt{ _pendingShapeKeys.find(raw) }; keyIt != _pendingShapeKeys.end())
			{
				bool building{ false };
				for (const PhysicsShapeKey& key : keyIt->second)
				{
					building = building || _shapes.Query(key).state == PhysicsShapeState::Building;
				}
				if (building)
				{
					_pendingMeshBindings.insert(raw);
					continue;
				}
				carried = std::move(keyIt->second);
				_pendingShapeKeys.erase(keyIt);
			}
			if (Entity* entity{ _world.GetEntity(id) })
			{
				BindEntity(*entity, id);
			}
			for (const PhysicsShapeKey& key : carried)
			{
				_shapes.Release(key); // 結線側が新たに参照を取った(or 取れなかった)後に持ち越し分を返す
			}
		}
	}

	void WorldPhysicsAttachment::RetryPendingTerrainBindings()
	{
		if (_pendingTerrainBindings.empty())
		{
			return;
		}
		// TryBindTerrain が再 insert しうるので、いったん引き取ってから回す。未ロードの間は Body を作らない(安い)。
		std::unordered_set<uint64_t> pending{ std::move(_pendingTerrainBindings) };
		_pendingTerrainBindings.clear();
		for (const uint64_t raw : pending)
		{
			const EntityHandle id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				UnbindTerrain(raw);
				(void)TryBindTerrain(*entity, id);
			}
		}
	}

	void WorldPhysicsAttachment::RetryPendingPlacedBindings(const bool shapesReady)
	{
		if (_pendingPlacedBindings.empty())
		{
			_placedRetryCountdown = 0; // 次に pending が積まれたら最初の poll で試す
			return;
		}
		// 何も変わっていない間は間隔を空ける(product/型メッシュのロード完了は通知が無いので間隔で拾う)。
		constexpr uint32_t kPlacedRetryIntervalPolls{ 15 };
		if (!shapesReady && _placedRetryCountdown > 0)
		{
			--_placedRetryCountdown;
			return;
		}
		_placedRetryCountdown = kPlacedRetryIntervalPolls;
		std::unordered_set<uint64_t> pending{ std::move(_pendingPlacedBindings) };
		_pendingPlacedBindings.clear();
		for (const uint64_t raw : pending)
		{
			const EntityHandle id{ raw };
			// 構築待ちの参照は持ち越す(RetryPendingMeshBindings と同じ理由)。
			std::vector<PhysicsShapeKey> carried{};
			if (const auto keyIt{ _pendingPlacedShapeKeys.find(raw) }; keyIt != _pendingPlacedShapeKeys.end())
			{
				bool building{ false };
				for (const PhysicsShapeKey& key : keyIt->second)
				{
					building = building || _shapes.Query(key).state == PhysicsShapeState::Building;
				}
				if (building)
				{
					_pendingPlacedBindings.insert(raw);
					continue;
				}
				carried = std::move(keyIt->second);
				_pendingPlacedShapeKeys.erase(keyIt);
			}
			if (Entity* entity{ _world.GetEntity(id) })
			{
				UnbindPlacedInstances(raw); // 配置だけ外す(地形 Body・collider には触らない)
				(void)TryBindPlacedInstances(*entity, id);
			}
			for (const PhysicsShapeKey& key : carried)
			{
				_shapes.Release(key);
			}
		}
	}

	void WorldPhysicsAttachment::ValidatePlacedProducts()
	{
		if (_resources == nullptr || _placedBodies.empty())
		{
			return;
		}
		std::vector<uint64_t> stale{};
		for (const auto& [raw, binding] : _placedBodies)
		{
			Entity* entity{ _world.GetEntity(EntityHandle{ raw }) };
			const PlacedInstancesComponent* component{ entity != nullptr ? entity->FindComponentByType<PlacedInstancesComponent>() : nullptr };
			if (component == nullptr)
			{
				stale.push_back(raw);
				continue;
			}
			// TryBindPlacedInstances と同じ観測規則(正本 → 無ければ component のピン)。
			const TResourcePtr<ResPlacedInstances> current{ _resources->TryGet<ResPlacedInstances>(
				ResourceId{ component->Placed().GetResourceId() }, LoadPolicy::SelfOnly) };
			const ResPlacedInstances* product{ current ? current.Get() : component->Placed().Get() };
			if (product != binding.product || (product != nullptr && product->Generation() != binding.generation))
			{
				stale.push_back(raw);
			}
		}
		for (const uint64_t raw : stale)
		{
			ZEN_LOG(LogPhysicsIntegration, Info, u8"焼き込み配置の product が差し替わったので衝突体を結線し直します: entity={Id}", raw);
			UnbindPlacedInstances(raw);
			const EntityHandle id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				(void)TryBindPlacedInstances(*entity, id);
			}
		}
	}

	void WorldPhysicsAttachment::ValidateTerrainResources()
	{
		if (_terrainBoundSources.empty())
		{
			return;
		}
		std::vector<uint64_t> stale{};
		for (const auto& [raw, source] : _terrainBoundSources)
		{
			Entity* entity{ _world.GetEntity(EntityHandle{ raw }) };
			const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
			const ResTerrain* current{ component != nullptr ? component->Terrain().Get() : nullptr };
			if (current == nullptr || !current->IsLoaded())
			{
				continue; // 読み直し中(新しい方が揃うまで古い Body で当たる)
			}
			if (current != source.terrain || current->Generation() != source.generation)
			{
				stale.push_back(raw);
			}
		}
		for (const uint64_t raw : stale)
		{
			ZEN_LOG(LogPhysicsIntegration, Info, u8"地形のリソースが読み直されたのでコリジョンを結線し直します: entity={Id}", raw);
			UnbindTerrain(raw);
			const EntityHandle id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				(void)TryBindTerrain(*entity, id);
			}
		}
	}

	void WorldPhysicsAttachment::UnbindTerrain(const uint64_t entityRaw)
	{
		_pendingTerrainBindings.erase(entityRaw);
		if (const auto terrainIt{ _terrainBodies.find(entityRaw) }; terrainIt != _terrainBodies.end())
		{
			for (const PhysicsBodyId body : terrainIt->second)
			{
				if (body.IsValid())
				{
					_physics.DestroyBody(body);
				}
			}
			_terrainBodies.erase(terrainIt);
		}
		_terrainBoundSources.erase(entityRaw);
	}

	void WorldPhysicsAttachment::UnbindPlacedInstances(const uint64_t entityRaw)
	{
		_pendingPlacedBindings.erase(entityRaw);
		if (const auto keyIt{ _pendingPlacedShapeKeys.find(entityRaw) }; keyIt != _pendingPlacedShapeKeys.end())
		{
			for (const PhysicsShapeKey& key : keyIt->second)
			{
				_shapes.Release(key); // 構築待ちで握っていた参照
			}
			_pendingPlacedShapeKeys.erase(keyIt);
		}
		if (const auto placedIt{ _placedBodies.find(entityRaw) }; placedIt != _placedBodies.end())
		{
			for (const PhysicsBodyId body : placedIt->second.bodies)
			{
				_physics.DestroyBody(body);
			}
			for (const PhysicsShapeKey& key : placedIt->second.shapeKeys)
			{
				_shapes.Release(key);
			}
			_placedBodies.erase(placedIt);
		}
	}

	void WorldPhysicsAttachment::UnbindEntity(EntityHandle id)
	{
		_characters.erase(static_cast<uint64_t>(id));
		_pendingMeshBindings.erase(static_cast<uint64_t>(id));
		if (const auto keyIt{ _pendingShapeKeys.find(static_cast<uint64_t>(id)) }; keyIt != _pendingShapeKeys.end())
		{
			for (const PhysicsShapeKey& key : keyIt->second)
			{
				_shapes.Release(key); // 構築待ちで握っていた参照
			}
			_pendingShapeKeys.erase(keyIt);
		}
		UnbindPlacedInstances(static_cast<uint64_t>(id));
		UnbindTerrain(static_cast<uint64_t>(id));
		const auto it{ _bindings.find(static_cast<uint64_t>(id)) };
		if (it == _bindings.end())
		{
			return;
		}
		_physics.DestroyBody(it->second.body);
		_physics.DestroyBody(it->second.queryBody);
		for (const PhysicsShapeKey& key : it->second.shapeKeys)
		{
			_shapes.Release(key);
		}
		_bindings.erase(it);
	}

	void WorldPhysicsAttachment::PollBindings()
	{
		const bool shapesReady{ _shapes.Poll() }; // ワーカー構築の完了を登録(Ready になった形状で pending が結線できる)
		RetryPendingMeshBindings();               // collider のメッシュロード/形状構築待ちを再試行(完了で剛体が生える)
		RetryPendingTerrainBindings();            // 地形だけ(配置 Body は触らない)
		ValidateTerrainResources();               // 地形リソースの読み直し(保存 → 再 cook / ライブ cook)を検出して結線し直す
		ValidatePlacedProducts();                 // 配置 product の再ロード(ベイク後)を検出して結線し直す
		RetryPendingPlacedBindings(shapesReady);  // 配置だけ(地形 Body は触らない・間隔付き)
	}

	void WorldPhysicsAttachment::BeginPlay()
	{
		_playing = true;
		_accumulator = 0.0f; // 編集中に溜まった dt を持ち込まない
	}

	void WorldPhysicsAttachment::EndPlay()
	{
		_playing = false;
	}

	void WorldPhysicsAttachment::Step(float deltaSeconds)
	{
		PollBindings();
		_accumulator += (std::max)(deltaSeconds, 0.0f);
		uint32_t steps{ 0 };
		while (_accumulator >= _settings.fixedDeltaSeconds && steps < _settings.maxStepsPerFrame)
		{
			// ゲームプレイの固定ステップ(スクリプトの FixedStep)を先に走らせる。この 1 ステップで
			// 加えられた力・速度が、直後の _physics.Step にそのまま乗る = 1:1 の対応が保証される。
			if (_onPreStep)
			{
				_onPreStep(_settings.fixedDeltaSeconds);
			}
			_physics.Step(_settings.fixedDeltaSeconds);
			UpdateCharacters(_settings.fixedDeltaSeconds); // 剛体確定後にキャラクターを解く
			_accumulator -= _settings.fixedDeltaSeconds;
			++steps;
		}
		// ヒッチで積み過ぎた残りは捨てる(spiral of death 防止。以後のフレームは実時間から遅れてよい)。
		if (_accumulator >= _settings.fixedDeltaSeconds)
		{
			_accumulator = 0.0f;
		}
		if (steps > 0)
		{
			WriteBackTransforms();
		}
	}

	void WorldPhysicsAttachment::UpdateCharacters(float fixedDeltaSeconds)
	{
		const Vector3f gravity{ _physics.Gravity() };
		for (auto& [entityRaw, binding] : _characters)
		{
			PhysicsCharacter& character{ *binding.character };
			// **ここが本添付の「移動ロジック」の上限**(境界の詳細は PhysicsCharacter.h):
			// 水平 = 希望速度そのまま、垂直 = 接地で 0(+要求ジャンプ)/空中は重力積分。
			// 歩行/水泳/壁走り等の移動モードはゲームプレイ層(C#)が希望速度の計算で表現する。
			const Vector3f current{ character.GetLinearVelocity() };
			float vertical{ current.GetY() };
			const bool grounded{ character.GetGroundState() == PhysicsGroundState::OnGround };
			if (grounded)
			{
				vertical = binding.pendingJumpSpeed > 0.0f ? binding.pendingJumpSpeed : 0.0f;
			}
			else
			{
				vertical += gravity.GetY() * fixedDeltaSeconds;
			}
			binding.pendingJumpSpeed = 0.0f;
			character.SetLinearVelocity(Vector3f{
				binding.moveVelocity.GetX(), vertical, binding.moveVelocity.GetZ() });
			character.Update(fixedDeltaSeconds);
		}
	}

	void WorldPhysicsAttachment::WriteBackTransforms()
	{
		for (const auto& [entityRaw, binding] : _bindings)
		{
			if (!binding.dynamic || !_physics.IsBodyActive(binding.body))
			{
				continue; // スリープ中は動いていない=書き戻し不要
			}
			Vector3f position{};
			Quaternion rotation{};
			if (_physics.GetBodyTransform(binding.body, position, rotation))
			{
				if (binding.queryBody.IsValid())
				{
					_physics.SetBodyTransform(binding.queryBody, position, rotation); // Query(Sensor)は solid に追従
				}
				WriteBackEntityTransform(EntityHandle{ entityRaw }, position, &rotation);
			}
		}
		for (const auto& [entityRaw, binding] : _characters)
		{
			// キャラクターは直立固定(回転はゲームプレイの見た目 = 物理は書かない)。位置のみ書き戻す。
			WriteBackEntityTransform(EntityHandle{ entityRaw }, binding.character->GetPosition(), nullptr);
		}
	}

	void WorldPhysicsAttachment::WriteBackEntityTransform(EntityHandle id, const Vector3f& position,
		const Quaternion* rotation)
	{
		Entity* entity{ _world.GetEntity(id) };
		TransformComponent* transform{ entity != nullptr
			? entity->FindComponentByType<TransformComponent>() : nullptr };
		if (transform == nullptr)
		{
			return;
		}

		// 物理はワールド空間 → 親があればローカルへ逆合成(スケールは物理が触らない=現状維持)。
		WorldTransform bodyWorld{};
		bodyWorld.translation = position;
		bodyWorld.rotation = rotation != nullptr ? *rotation : transform->GetLocalRotation();
		bodyWorld.scale = Vector3f{ 1.0f, 1.0f, 1.0f };
		const EntityHandle parent{ entity->GetParent() };
		if (!(parent == EntityHandle{}))
		{
			const WorldTransform local{ ToLocalTransform(ComputeWorldTransform(_world, parent), bodyWorld) };
			transform->SetLocalTransform(local.translation,
				rotation != nullptr ? local.rotation : transform->GetLocalRotation(),
				transform->GetLocalScale());
		}
		else
		{
			transform->SetLocalTransform(position,
				rotation != nullptr ? *rotation : transform->GetLocalRotation(),
				transform->GetLocalScale());
		}
		if (_onEntityMoved)
		{
			_onEntityMoved(id);
		}
	}

	bool WorldPhysicsAttachment::SetCharacterMoveVelocity(EntityHandle id, const Vector3f& horizontalVelocity)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		it->second.moveVelocity = Vector3f{ horizontalVelocity.GetX(), 0.0f, horizontalVelocity.GetZ() };
		return true;
	}

	bool WorldPhysicsAttachment::RequestCharacterJump(EntityHandle id, float jumpSpeed)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		it->second.pendingJumpSpeed = (std::max)(jumpSpeed, 0.0f);
		return true;
	}

	bool WorldPhysicsAttachment::TryGetCharacterGroundState(EntityHandle id, PhysicsGroundState& outState) const
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		outState = it->second.character->GetGroundState();
		return true;
	}

	void WorldPhysicsAttachment::OnEntityReady(EntityHandle id, Entity& entity)
	{
		BindEntity(entity, id);
	}

	void WorldPhysicsAttachment::OnEntityDestroyed(EntityHandle id, Entity& entity)
	{
		(void)entity;
		UnbindEntity(id);
	}

	void WorldPhysicsAttachment::OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component)
	{
		(void)entity;
		// collider/剛体/コントローラ/StaticMesh が外れた = 物理表現は無効(再結線は次の Ready/明示 Bind で)。
		if (Cast<ColliderComponent>(&component) != nullptr || Cast<RigidBodyComponent>(&component) != nullptr
			|| Cast<CharacterControllerComponent>(&component) != nullptr
			|| Cast<StaticMeshComponent>(&component) != nullptr)
		{
			UnbindEntity(id);
			return;
		}
		// 地形 / 焼き込み配置が外れた = その Body 群だけを外す(残すと当たり判定だけが残る幽霊になる)。
		// 同じ entity の他方(地形 ⇄ 配置)は独立に結線されているので残す。
		if (Cast<TerrainComponent>(&component) != nullptr)
		{
			UnbindTerrain(static_cast<uint64_t>(id));
		}
		else if (Cast<PlacedInstancesComponent>(&component) != nullptr)
		{
			UnbindPlacedInstances(static_cast<uint64_t>(id));
		}
	}

	WorldPhysicsAttachment& GetWorldPhysicsAttachment(World& world)
	{
		WorldPhysicsAttachment* attachment{ world.Subsystems().Get<WorldPhysicsAttachment>() };
		ZEN_CHECK(attachment != nullptr); // この World は物理添付を持つ前提の文脈で呼ばれている
		return *attachment;
	}
}

// この TU の静的登録子を消させないリンクアンカー(<Module>Module.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(PhysicsIntegrationWorldPhysicsAttachment)
