#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include "ColliderShapeDesc.h" // collider → PhysicsShapeDesc(ボディ無しクエリと共有)
#include "CollisionProfileResolve.h" // プリセット名 → 衝突プロファイル(CollisionChannels.md)
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h> // Foot IK の接地レイの口を差し込む相手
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
#include <ZnEngine/Assets/PlacedSectorDiff.h> // セクタの同一性と差分(§13.17.1)
#include <ZnCore/Math/Hash.h>
#include <bit>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnPlacementCook/PlacementGeometry.h> // UnpackSmallestThree
#include <ZnPlacementCook/PlacementTypes.h>    // PlacedInstanceFlags
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h> // physics.DisplayInterpolation
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Hal/PlatformInstant.h> // 地形結線の準備/公開の計測(ResourceGenerationSwap.md §0)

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

	namespace
	{
		/**
		* Foot IK の接地レイの口(Docs/Design/AnimationLayersIk.md §2-9)= シミュレーションのボディへの PhysicsWorld::CastRay。
		* キャラクター(CharacterVirtual)はボディを持たないので自分には当たらない。
		*/
		class PhysicsAnimGroundProbe final : public IAnimGroundProbe
		{
		public:
			explicit PhysicsAnimGroundProbe(const PhysicsWorld& physics) : _physics{ physics } {}

			bool CastGroundRay(const Vector3f& origin, const Vector3f& unitDirection, const float maxDistance,
				const AnimGroundTraceFilter& filter, AnimGroundHit& outHit) const override
			{
				const PhysicsQueryChannelFilter channelFilter{ .traceChannel = filter.traceChannel,
					.objectTypeMask = filter.objectTypeMask };
				PhysicsRayHit hit{};
				if (!_physics.CastRay(origin, unitDirection, maxDistance, channelFilter, hit))
				{
					return false;
				}
				outHit.position = hit.position;
				outHit.normal = hit.normal;
				return true;
			}

		private:
			const PhysicsWorld& _physics;
		};

		/**
		* 地形の全 LOD0 セクタの HeightField 形状を構築する(ResourceGenerationSwap.md §2.2 の「準備」= ワールドに触れない。
		* PhysicsWorld::CookShape は純関数なのでワーカーへ出せる)。physics bulk = lod==0 の record 採番順(z 外側 x 内側)に
		* 257² 連結。shapes[sector] は構築失敗でも枠を残す(添字 = セクタ採番順)。戻り値 = 全セクタ構築成功。
		*/
		bool CookTerrainSectorShapes(const ResTerrain& terrain, std::vector<PhysicsCookedShape>& outShapes, std::vector<Vector3f>& outOffsets)
		{
			outShapes.clear();
			outOffsets.clear();
			const Span<const float> heights{ terrain.PhysicsHeights() };
			const TerrainProduct& product{ *terrain.Product() };
			constexpr uint32_t n{ kTerrainSamplesPerNode };
			constexpr size_t kSamples{ static_cast<size_t>(n) * n };
			if (heights.empty())
			{
				return true; // 物理高さの無い地形 = 当たりなし(失敗ではない)
			}
			const float sectorSize{ product.sampleSpacing * kTerrainQuadsPerNode };
			bool allValid{ true };
			size_t sector{ 0 };
			for (const TerrainNodeRecord& record : terrain.Nodes())
			{
				if (record.lod != 0)
				{
					continue;
				}
				if ((sector + 1) * kSamples > heights.size())
				{
					break;
				}
				PhysicsShapeDesc shape{};
				shape.type = PhysicsShapeType::HeightField;
				shape.heightSamples = heights.data() + sector * kSamples;
				shape.heightSampleCount = n;
				shape.heightOffset = Vector3f{
					product.originX + static_cast<float>(record.gridX) * sectorSize,
					product.originY,
					product.originZ + static_cast<float>(record.gridZ) * sectorSize };
				shape.heightScale = Vector3f{ product.sampleSpacing, 1.0f, product.sampleSpacing };
				outShapes.push_back(PhysicsWorld::CookShape(shape));
				allValid = allValid && outShapes.back().IsValid();
				outOffsets.push_back(shape.heightOffset);
				++sector;
			}
			return allValid;
		}
	}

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

	void WorldPhysicsAttachment::DeclareDependencies(WorldSubsystemDependencyBuilder& builder) const
	{
		builder.Optional<WorldAnimationAttachment>(); // 接地レイの口を差し込む相手(先に初期化・後に終了)
	}

	void WorldPhysicsAttachment::Initialize(WorldSubsystemCollection& collection)
	{
		if (WorldAnimationAttachment* const animation{ collection.Get<WorldAnimationAttachment>() })
		{
			_animGroundProbe = std::make_unique<PhysicsAnimGroundProbe>(_physics);
			animation->SetGroundProbe(_animGroundProbe.get());
			_animation = animation;
		}
	}

	void WorldPhysicsAttachment::Deinitialize()
	{
		if (_animation != nullptr && _animation->GroundProbe() == _animGroundProbe.get())
		{
			_animation->SetGroundProbe(nullptr);
		}
		_animation = nullptr;
		_animGroundProbe.reset();
	}

	WorldPhysicsAttachment::~WorldPhysicsAttachment()
	{
		// tick は TickFunction の RAII が解除する。observer は World より先に外す契約。
		_world.RemoveObserver(*this);
		if (_adoption != nullptr)
		{
			_adoption->UnregisterConsumer(*this); // 採用判断サブシステムは本添付より先に Register = 後に破棄される
			_adoption = nullptr;
		}
		_characters.clear(); // PhysicsCharacter は _physics より先に破棄する契約
		for (const auto& [entityRaw, binding] : _bindings)
		{
			_physics.DestroyBody(binding.body);
			_physics.DestroyBody(binding.queryBody);
		}
		_bindings.clear();
		if (_placedAdoption != nullptr)
		{
			_placedAdoption->UnregisterConsumer(*this); // 採用判断は本添付より先に Register = 後に破棄される
			_placedAdoption = nullptr;
		}
		for (auto& [entityRaw, delta] : _placedPrepared)
		{
			DiscardPlacedDelta(delta);
		}
		_placedPrepared.clear();
		for (auto& [entityRaw, placed] : _placedBodies)
		{
			for (auto& [key, sector] : placed.sectors)
			{
				_physics.DestroyBodies(Span<const PhysicsBodyId>{ sector.bodies.data(), sector.bodies.size() }, true);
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
			binding.interpolate = controller->Interpolate();
			binding.history.Reset(desc.position, Quaternion::Identity); // 結線の位置から滑らない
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
			for (const auto& [key, sector] : placed.sectors)
			{
				for (const PhysicsBodyId instance : sector.bodies)
				{
					if (instance == body)
					{
						return EntityHandle{ raw };
					}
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
		bool interpolate{ true };
		PhysicsBodyDesc desc{};
		if (const RigidBodyComponent* rigidBody{ entity.FindComponentByType<RigidBodyComponent>() })
		{
			interpolate = rigidBody->Interpolate();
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
		binding.interpolate = interpolate;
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
		binding.history.Reset(world.translation, world.rotation); // 結線の姿勢から滑らない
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
		if (terrain->PhysicsHeights().empty())
		{
			return false;
		}
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const uint64_t raw{ static_cast<uint64_t>(id) };

		// bodies[sector] = そのセクタの Body(生成失敗は無効 id のまま枠を残す = 添字とセクタ採番順を一致させる)。
		//
		// 準備(形状構築 = CookShape。ワールドに触れない・失敗し得る)と公開(AdoptShape + CreateBody = ワールドへ登録)を
		// 分ける(ResourceGenerationSwap.md §2.2)。世代切り替えでは採用前に PrepareTerrainGeneration が準備済み
		// (_preparedTerrains)なので、ここは公開だけ(≒0.1 ms)。初回ロード / 準備が無いときはその場で構築する。
		const PhysicsCollisionProfile profile{ ResolveCollisionProfile(_world, terrainComponent->CollisionPreset(),
			terrainComponent->ObjectChannel(), terrainComponent->CollisionResponses()) };
		std::vector<PhysicsCookedShape> cooked{};
		std::vector<Vector3f> offsets{};
		bool fromPrepared{ false };
		const PlatformInstant cookStart{ PlatformInstant::Now() };
		if (const auto preparedIt{ _preparedTerrains.find(raw) }; preparedIt != _preparedTerrains.end()
			&& preparedIt->second.terrain == terrain && preparedIt->second.generation == terrain->Generation()
			&& preparedIt->second.complete && preparedIt->second.job)
		{
			cooked = std::move(preparedIt->second.job->shapes);
			offsets = std::move(preparedIt->second.job->offsets);
			_preparedTerrains.erase(preparedIt);
			fromPrepared = true;
		}
		else
		{
			_preparedTerrains.erase(raw); // 別世代の準備は捨てる
			(void)CookTerrainSectorShapes(*terrain, cooked, offsets);
		}
		const double cookMs{ cookStart.ElapsedAsSeconds() * 1000.0 };
		if (cooked.empty())
		{
			return false;
		}
		std::vector<PhysicsBodyId> bodies{};
		bodies.reserve(cooked.size());
		uint32_t created{ 0 };
		const PlatformInstant publishStart{ PlatformInstant::Now() };
		for (size_t sector = 0; sector < cooked.size(); ++sector)
		{
			PhysicsBodyId body{};
			const PhysicsShapeId shapeId{ _physics.AdoptShape(std::move(cooked[sector])) };
			if (shapeId.IsValid())
			{
				PhysicsBodyDesc desc{};
				desc.motionType = PhysicsMotionType::Static;
				desc.position = world.translation; // MVP: 平行移動のみ(回転/スケールは無視)
				desc.profile = profile;
				desc.rotation = Quaternion::Identity;
				body = _physics.CreateBody(shapeId, Vector3f{ 1.0f, 1.0f, 1.0f }, desc);
				_physics.DestroyShape(shapeId); // Body が Jolt の参照で形状を保持する(共有形状のハンドルは残さない)
			}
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
		}
		const double publishMs{ publishStart.ElapsedAsSeconds() * 1000.0 };
		ZEN_LOG(LogPhysicsIntegration, Info,
			u8"Terrain コリジョンを結線: entity={Id} sectors={Count} created={Created} 形状構築={CookMs}ms(準備済み={Prepared}) Body登録={PublishMs}ms",
			static_cast<uint64_t>(id), static_cast<uint32_t>(bodies.size()), created, cookMs, fromPrepared, publishMs);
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

	uint32_t WorldPhysicsAttachment::PlacedBoundGeneration(const EntityHandle id) const noexcept
	{
		const auto it{ _placedBodies.find(static_cast<uint64_t>(id)) };
		return it != _placedBodies.end() ? it->second.generation : 0u;
	}

	size_t WorldPhysicsAttachment::PlacedBodyCount() const noexcept
	{
		size_t count{ 0 };
		for (const auto& [entityRaw, placed] : _placedBodies)
		{
			for (const auto& [key, sector] : placed.sectors)
			{
				count += sector.bodies.size();
			}
		}
		return count;
	}

	TResourcePtr<ResPlacedInstances> WorldPhysicsAttachment::PlacedProductToFollow(const PlacedInstancesComponent& component) const
	{
		// 採用判断がある World: component の世代(= 描画と物理の両方が準備を終えて採用した世代)に従う。準備中の新世代へは自分で進まない。
		if (_placedAdoption != nullptr && component.Placed() && component.Placed()->IsLoaded())
		{
			return component.Placed();
		}
		// 採用判断の無い World / 初回: 正本(無ければ component のピン)。
		TResourcePtr<ResPlacedInstances> fresh{ _resources != nullptr
			? _resources->TryGet<ResPlacedInstances>(ResourceId{ component.Placed().GetResourceId() }, LoadPolicy::SelfOnly)
			: TResourcePtr<ResPlacedInstances>{} };
		return fresh ? fresh : component.Placed();
	}

	void WorldPhysicsAttachment::DiscardPlacedDelta(PlacedDelta& delta)
	{
		for (auto& [key, sector] : delta.built)
		{
			_physics.DestroyBodies(Span<const PhysicsBodyId>{ sector.bodies.data(), sector.bodies.size() }, false);
		}
		delta.built.clear();
		for (const PhysicsShapeKey& key : delta.shapeKeys)
		{
			_shapes.Release(key);
		}
		delta.shapeKeys.clear();
	}

	GenerationPrepareState WorldPhysicsAttachment::BuildPlacedDelta(Entity& entity, const EntityHandle id,
		const TResourcePtr<ResPlacedInstances>& next, PlacedDelta& out)
	{
		// 前回の試行で作った未公開 Body は捨ててやり直す(冪等)。形状の参照は**新しい参照を取った後に**返す:
		// 先に返すと構築中 / 構築直後の形状が参照 0 で破棄され、次の Acquire がまた構築から始まる(非同期構築で永久に Preparing)。
		std::vector<PhysicsShapeKey> previousKeys{ std::move(out.shapeKeys) };
		out.shapeKeys.clear();
		DiscardPlacedDelta(out);
		const auto releasePrevious{ [this, &previousKeys]() {
			for (const PhysicsShapeKey& key : previousKeys)
			{
				_shapes.Release(key);
			}
			previousKeys.clear();
		} };
		out = PlacedDelta{};
		out.next = next;
		const ResPlacedInstances* product{ next.Get() };
		if (product == nullptr || !product->IsLoaded() || _resources == nullptr)
		{
			releasePrevious();
			return out.state = GenerationPrepareState::Preparing;
		}
		out.generation = product->Generation();
		const uint64_t raw{ static_cast<uint64_t>(id) };
		const PlacedBinding* current{ nullptr };
		if (const auto it{ _placedBodies.find(raw) }; it != _placedBodies.end())
		{
			current = &it->second;
			out.baseProduct = it->second.product;
			out.baseGeneration = it->second.generation;
		}

		// ---- 型ごとの共有形状(collision=Static の型だけ)と署名(メッシュの資産 ID + 世代 + 当たりのハッシュ + 種類)----
		const Span<const PlacementTypeRecord> types{ product->Types() };
		std::vector<PhysicsShapeId> shapes(types.size());
		out.typeSignatures.assign(types.size(), 0);
		uint64_t wantedMask{ 0 };
		bool pending{ false };
		for (uint32_t t = 0; t < types.size(); ++t)
		{
			if ((types[t].flags & 2u) == 0 || !types[t].meshGuid.IsValid())
			{
				continue;
			}
			const TResourcePtr<ResStaticMesh> mesh{ _resources->TryGet<ResStaticMesh>(ResourceId{ types[t].meshGuid }, LoadPolicy::SelfOnly) };
			if (!mesh)
			{
				pending = true;
				continue;
			}
			const MeshCollisionQuery data{ mesh->CollisionData(MeshCollisionRequest::AssetDefault) };
			if (data.state == CollisionDataState::NotLoaded)
			{
				pending = true;
				continue;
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
				out.shapeKeys.push_back(key);
				pending = true;
				break;
			case PhysicsShapeState::Failed:
				_shapes.Release(key);
				break;
			case PhysicsShapeState::Ready:
				out.shapeKeys.push_back(key);
				shapes[t] = acquired.shape;
				wantedMask |= PlacedTypeBit(t);
				out.typeSignatures[t] = Hash::Combine64(Hash::Combine64(Hash::Combine64(types[t].meshGuid.low, types[t].meshGuid.high),
					Hash::Combine64(mesh->Generation(), mesh->CollisionHash())), static_cast<uint64_t>(data.kind));
				break;
			}
		}
		releasePrevious(); // 新しい参照を取り終えた(同じ形状なら参照数は減らない)
		if (pending)
		{
			return out.state = GenerationPrepareState::Preparing; // 形状 / メッシュ待ち = 旧 Body のまま(次の poll でやり直す)
		}

		// ---- セクタの署名(結果ハッシュ × 当たる型の署名 × 平行移動)と差分 ----
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const PlacementProduct& root{ *product->Product() };
		const Vector3f origin{ root.originX + world.translation.GetX(), root.originY + world.translation.GetY(), root.originZ + world.translation.GetZ() };
		out.salt = Hash::Combine64(Hash::Combine64(std::bit_cast<uint32_t>(origin.GetX()), std::bit_cast<uint32_t>(origin.GetY())),
			Hash::Combine64(std::bit_cast<uint32_t>(origin.GetZ()), std::bit_cast<uint32_t>(root.sectorSize)));
		const Span<const PlacementSectorRecord> sectors{ product->Sectors() };
		std::unordered_map<uint64_t, uint32_t> sectorIndexOf{};
		for (uint32_t s = 0; s < sectors.size(); ++s)
		{
			const uint64_t mask{ product->SectorTypeMask(s) & wantedMask };
			if (sectors[s].instanceCount == 0 || mask == 0)
			{
				continue; // 当たる個体の無いセクタは持たない
			}
			const uint64_t key{ PlacedSectorKey(sectors[s].sectorX, sectors[s].sectorZ) };
			out.signatures[key] = PlacedSectorSignatureOf(product->SectorResultHash(s), mask, out.salt,
				Span<const uint64_t>{ out.typeSignatures.data(), out.typeSignatures.size() });
			sectorIndexOf[key] = s;
		}
		std::unordered_map<uint64_t, uint64_t> previous{};
		if (current != nullptr)
		{
			for (const auto& [key, sector] : current->sectors)
			{
				previous[key] = sector.signature;
			}
		}
		const PlacedSectorDelta delta{ DiffPlacedSectors(previous, out.signatures) };
		out.removed = delta.removed;

		// ---- 変わったセクタだけ未公開 Body を作る(公開は採用時に一括)----
		std::vector<PlacedInstanceProduct> instances{};
		uint32_t rejected{ 0 };
		uint32_t createFailed{ 0 }; // Body を作れなかった個体(maxBodies 超過等)
		for (const uint64_t key : delta.changed)
		{
			const uint32_t s{ sectorIndexOf[key] };
			PlacedSectorBodies built{};
			built.signature = out.signatures[key];
			if (product->ReadSectorInstances(s, instances))
			{
				for (const PlacedInstanceProduct& inst : instances)
				{
					if (inst.type >= types.size() || (wantedMask & PlacedTypeBit(inst.type)) == 0 || !shapes[inst.type].IsValid())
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
					const PhysicsBodyId body{ _physics.CreateBodyUnpublished(shapes[inst.type], Vector3f{ decoded.scale, decoded.scale, decoded.scale }, desc) };
					if (body.IsValid())
					{
						built.bodies.push_back(body);
					}
					else
					{
						++createFailed;
					}
				}
			}
			out.built.emplace(key, std::move(built));
		}
		if (createFailed > 0)
		{
			if (current != nullptr)
			{
				// 世代の切り替え: 新しいセクタ一式が揃わない = 採用しない(旧 Body を保持)。準備した分は破棄。
				// 旧と新の Body が同時に存在する期間があるので、上限(PhysicsWorld maxBodies)の余裕が要る。
				ZEN_LOG(LogPhysicsIntegration, Warning,
					u8"焼き込み配置: 新世代の Body を {Failed} 個作れなかったので採用しません(旧配置を維持・変更セクタ={Changed}・現在の Body={Bodies}。物理の Body 上限を確認)",
					createFailed, static_cast<uint32_t>(delta.changed.size()), _physics.BodyCount());
				DiscardPlacedDelta(out);
				return out.state = GenerationPrepareState::Failed;
			}
			// 初回(守る旧配置が無い): 作れた分だけ当てる(従来どおり)。
			ZEN_LOG(LogPhysicsIntegration, Warning,
				u8"焼き込み配置: Body を {Failed} 個作れませんでした(物理の Body 上限を確認・entity={Id})", createFailed, raw);
		}
		if (rejected > 0)
		{
			ZEN_LOG(LogPhysicsIntegration, Warning, u8"焼き込み配置: 退化した個体 {Count} 個は当たりを作りません(entity={Id})", rejected, raw);
		}
		(void)entity;
		return out.state = GenerationPrepareState::Ready;
	}

	void WorldPhysicsAttachment::CommitPlacedDelta(const uint64_t entityRaw, PlacedDelta&& delta)
	{
		const PlatformInstant start{ PlatformInstant::Now() };
		PlacedBinding& binding{ _placedBodies[entityRaw] };
		// 旧 Body(変わった / 無くなったセクタ)を一括で外す → 新 Body を一括で公開 = 同じ物理ステップの境界で入れ替わる。
		std::vector<PhysicsBodyId> retired{};
		const auto retire{ [&](const uint64_t key) {
			if (const auto it{ binding.sectors.find(key) }; it != binding.sectors.end())
			{
				retired.insert(retired.end(), it->second.bodies.begin(), it->second.bodies.end());
				binding.sectors.erase(it);
			}
		} };
		for (const uint64_t key : delta.removed)
		{
			retire(key);
		}
		std::vector<PhysicsBodyId> published{};
		for (auto& [key, sector] : delta.built)
		{
			retire(key);
			published.insert(published.end(), sector.bodies.begin(), sector.bodies.end());
		}
		_physics.DestroyBodies(Span<const PhysicsBodyId>{ retired.data(), retired.size() }, true);
		_physics.PublishBodies(Span<const PhysicsBodyId>{ published.data(), published.size() });
		const uint32_t changedSectors{ static_cast<uint32_t>(delta.built.size()) };
		++_placedCommitStats.commits;
		_placedCommitStats.changedSectors = changedSectors;
		_placedCommitStats.removedSectors = static_cast<uint32_t>(delta.removed.size());
		_placedCommitStats.retiredBodies = static_cast<uint32_t>(retired.size());
		_placedCommitStats.publishedBodies = static_cast<uint32_t>(published.size());
		for (auto& [key, sector] : delta.built)
		{
			binding.sectors.insert_or_assign(key, std::move(sector));
		}
		delta.built.clear();
		// 形状参照は新しい組へ(旧 Body は Jolt の参照で形状を保持していたが、除去済み)。
		for (const PhysicsShapeKey& key : binding.shapeKeys)
		{
			_shapes.Release(key);
		}
		binding.shapeKeys = std::move(delta.shapeKeys);
		delta.shapeKeys.clear();
		binding.typeSignatures = std::move(delta.typeSignatures);
		binding.product = delta.next.Get();
		binding.generation = delta.generation;
		binding.salt = delta.salt;
		size_t total{ 0 };
		for (const auto& [key, sector] : binding.sectors)
		{
			total += sector.bodies.size();
		}
		ZEN_LOG(LogPhysicsIntegration, Info,
			u8"[PlacedMeasure] physics commit entity={Id} 変更セクタ={Changed} 削除セクタ={Removed} 除去Body={Retired} 公開Body={Published} 総Body={Total} {Ms}ms",
			entityRaw, changedSectors, static_cast<uint32_t>(delta.removed.size()), static_cast<uint32_t>(retired.size()),
			static_cast<uint32_t>(published.size()), static_cast<uint32_t>(total), start.ElapsedAsSeconds() * 1000.0);
	}

	bool WorldPhysicsAttachment::TryBindPlacedInstances(Entity& entity, EntityHandle id)
	{
		const PlacedInstancesComponent* component{ entity.FindComponentByType<PlacedInstancesComponent>() };
		if (component == nullptr || !component->CollisionEnabled() || !component->Placed().GetResourceId().IsValid() || _resources == nullptr)
		{
			return false;
		}
		const uint64_t raw{ static_cast<uint64_t>(id) };
		const TResourcePtr<ResPlacedInstances> product{ PlacedProductToFollow(*component) };
		if (!product || !product->IsLoaded())
		{
			_pendingPlacedBindings.insert(raw); // 配置だけを間隔付きで再試行(地形 Body は触らない)
			return false;
		}
		// 採用判断が準備済みの差分(同じ世代・同じ基準)を持っていればそれを公開するだけ。無ければここで準備 → 公開(同期)。
		PlacedDelta& delta{ _placedPrepared[raw] };
		const auto bindingIt{ _placedBodies.find(raw) };
		const ResPlacedInstances* baseProduct{ bindingIt != _placedBodies.end() ? bindingIt->second.product : nullptr };
		const uint32_t baseGeneration{ bindingIt != _placedBodies.end() ? bindingIt->second.generation : 0u };
		const bool prepared{ delta.state == GenerationPrepareState::Ready && delta.next.Get() == product.Get()
			&& delta.generation == product->Generation() && delta.baseProduct == baseProduct && delta.baseGeneration == baseGeneration };
		const bool failedBefore{ delta.state == GenerationPrepareState::Failed && delta.next.Get() == product.Get()
			&& delta.generation == product->Generation() && delta.baseProduct == baseProduct && delta.baseGeneration == baseGeneration };
		if (failedBefore)
		{
			return false; // この世代(と基準)の準備は失敗済み = 旧 Body のまま。次の世代 / 型の変化で作り直す
		}
		if (!prepared)
		{
			const GenerationPrepareState state{ BuildPlacedDelta(entity, id, product, delta) };
			if (state == GenerationPrepareState::Failed)
			{
				return false; // 旧 Body を保持(再試行しない)
			}
			if (state != GenerationPrepareState::Ready)
			{
				_pendingPlacedBindings.insert(raw); // 形状 / メッシュ待ち(旧 Body は触らない)
				return false;
			}
		}
		PlacedDelta ready{ std::move(delta) };
		_placedPrepared.erase(raw);
		CommitPlacedDelta(raw, std::move(ready));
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
			// 構築中の形状を握っている準備はそのまま待つ(やり直しても同じ = 無駄な Acquire/Release をしない)。
			if (const auto it{ _placedPrepared.find(raw) }; it != _placedPrepared.end())
			{
				bool building{ false };
				for (const PhysicsShapeKey& key : it->second.shapeKeys)
				{
					building = building || _shapes.Query(key).state == PhysicsShapeState::Building;
				}
				if (building)
				{
					_pendingPlacedBindings.insert(raw);
					continue;
				}
			}
			if (Entity* entity{ _world.GetEntity(id) })
			{
				(void)TryBindPlacedInstances(*entity, id); // 差分だけ(旧 Body は準備が揃うまで残る)
			}
		}
	}

	void WorldPhysicsAttachment::ValidatePlacedProducts()
	{
		if (_resources == nullptr || _placedBodies.empty())
		{
			return;
		}
		std::vector<uint64_t> gone{};
		std::vector<uint64_t> stale{};
		for (const auto& [raw, binding] : _placedBodies)
		{
			Entity* entity{ _world.GetEntity(EntityHandle{ raw }) };
			const PlacedInstancesComponent* component{ entity != nullptr ? entity->FindComponentByType<PlacedInstancesComponent>() : nullptr };
			if (component == nullptr)
			{
				gone.push_back(raw);
				continue;
			}
			const TResourcePtr<ResPlacedInstances> product{ PlacedProductToFollow(*component) };
			if (product.Get() != binding.product || (product && product->Generation() != binding.generation))
			{
				stale.push_back(raw); // 採用済みの新世代(or 採用判断の無い World の正本)へ差分で進む
				continue;
			}
			// product は同じでも、型のメッシュが同じ資産 ID のまま読み直された(世代 / 当たりのハッシュが変わった)なら、その型を含むセクタを作り直す。
			const Span<const PlacementTypeRecord> types{ product ? product->Types() : Span<const PlacementTypeRecord>{} };
			bool typesChanged{ types.size() != binding.typeSignatures.size() };
			for (uint32_t t = 0; !typesChanged && t < types.size(); ++t)
			{
				if (binding.typeSignatures[t] == 0)
				{
					continue;
				}
				const TResourcePtr<ResStaticMesh> mesh{ _resources->TryGet<ResStaticMesh>(ResourceId{ types[t].meshGuid }, LoadPolicy::SelfOnly) };
				if (!mesh)
				{
					continue; // 読み直し中(旧 Body で当たり続ける)
				}
				const MeshCollisionQuery data{ mesh->CollisionData(MeshCollisionRequest::AssetDefault) };
				const uint64_t signature{ Hash::Combine64(Hash::Combine64(Hash::Combine64(types[t].meshGuid.low, types[t].meshGuid.high),
					Hash::Combine64(mesh->Generation(), mesh->CollisionHash())), static_cast<uint64_t>(data.kind)) };
				typesChanged = signature != binding.typeSignatures[t];
			}
			if (typesChanged)
			{
				stale.push_back(raw);
			}
		}
		for (const uint64_t raw : gone)
		{
			UnbindPlacedInstances(raw);
		}
		for (const uint64_t raw : stale)
		{
			const EntityHandle id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				(void)TryBindPlacedInstances(*entity, id); // 準備が揃わなければ旧 Body のまま pending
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
			const PlatformInstant unbindStart{ PlatformInstant::Now() };
			UnbindTerrain(raw);
			ZEN_LOG(LogPhysicsIntegration, Info, u8"旧 Terrain Body を除去: entity={Id} {Ms}ms", raw, unbindStart.ElapsedAsSeconds() * 1000.0);
			const EntityHandle id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				(void)TryBindTerrain(*entity, id);
			}
		}
	}

	TerrainGenerationPrepareState WorldPhysicsAttachment::PrepareTerrainGeneration(const EntityHandle id, const ResTerrain& next)
	{
		const uint64_t raw{ static_cast<uint64_t>(id) };
		Entity* entity{ _world.GetEntity(id) };
		const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
		if (component == nullptr || !component->IsCollisionEnabled())
		{
			return TerrainGenerationPrepareState::Ready; // 物理は使わない = 準備するものが無い
		}
		if (!next.IsLoaded())
		{
			return TerrainGenerationPrepareState::Preparing;
		}
		if (const auto it{ _preparedTerrains.find(raw) }; it != _preparedTerrains.end()
			&& it->second.terrain == &next && it->second.generation == next.Generation())
		{
			PreparedTerrain& prepared{ it->second };
			if (!prepared.complete)
			{
				if (!(prepared.task.IsValid() && prepared.task.IsComplete()))
				{
					return TerrainGenerationPrepareState::Preparing; // ワーカー構築中(旧世代を使い続ける)
				}
				prepared.complete = true;
				ZEN_LOG(LogPhysicsIntegration, Info, u8"地形の新世代の HeightField 形状を準備(ワーカー): entity={Id} generation={Gen} sectors={Count} {Ms}ms 成功={Ok}",
					raw, prepared.generation, static_cast<uint32_t>(prepared.job->shapes.size()), prepared.job->cookMs, prepared.job->allValid);
			}
			return prepared.job->allValid ? TerrainGenerationPrepareState::Ready : TerrainGenerationPrepareState::Failed; // 冪等
		}
		if (const auto it{ _preparedTerrains.find(raw) }; it != _preparedTerrains.end()
			&& !it->second.complete && !(it->second.task.IsValid() && it->second.task.IsComplete()))
		{
			return TerrainGenerationPrepareState::Preparing; // 同時準備の上限(§3-7)= entity ごと 1 本。古い世代の構築が終わるまで待つ
		}
		PreparedTerrain prepared{};
		prepared.terrain = &next;
		prepared.generation = next.Generation();
		prepared.job = std::make_shared<TerrainPrepareJob>();
		prepared.job->pin = TResourcePtr<ResTerrain>{ &next }; // 新世代を生かす(旧世代へ差し戻されても構築は安全に終わる)
		(void)next.PhysicsHeights(); // 物理 bulk はメインスレッドで常駐させる(遅延読みの mutable キャッシュ。ワーカーは読むだけ)
		const auto run{ [](TerrainPrepareJob& job)
			{
				const PlatformInstant start{ PlatformInstant::Now() };
				job.allValid = CookTerrainSectorShapes(*job.pin, job.shapes, job.offsets);
				job.cookMs = start.ElapsedAsSeconds() * 1000.0;
			} };
		if (_tasks != nullptr)
		{
			std::shared_ptr<TerrainPrepareJob> job{ prepared.job };
			prepared.task = _tasks->Launch(TaskDesc{ .name = u8"TerrainShapePrepare" }, [job, run]() { run(*job); });
			_preparedTerrains.insert_or_assign(raw, std::move(prepared));
			return TerrainGenerationPrepareState::Preparing;
		}
		// 同期構築(TaskSystem 無し = テスト/ヘッドレス)。
		run(*prepared.job);
		prepared.complete = true;
		ZEN_LOG(LogPhysicsIntegration, Info, u8"地形の新世代の HeightField 形状を準備(同期): entity={Id} generation={Gen} sectors={Count} {Ms}ms 成功={Ok}",
			raw, prepared.generation, static_cast<uint32_t>(prepared.job->shapes.size()), prepared.job->cookMs, prepared.job->allValid);
		const bool ok{ prepared.job->allValid };
		_preparedTerrains.insert_or_assign(raw, std::move(prepared));
		return ok ? TerrainGenerationPrepareState::Ready : TerrainGenerationPrepareState::Failed;
	}

	void WorldPhysicsAttachment::DiscardTerrainGeneration(const EntityHandle id)
	{
		_preparedTerrains.erase(static_cast<uint64_t>(id));
	}

	void WorldPhysicsAttachment::EnsureAdoptionRegistered()
	{
		if (_adoptionChecked)
		{
			return;
		}
		_adoptionChecked = true;
		_adoption = _world.Subsystems().Get<WorldTerrainGenerationAdoption>();
		if (_adoption != nullptr)
		{
			_adoption->RegisterConsumer(*this);
		}
		_placedAdoption = _world.Subsystems().Get<WorldPlacedGenerationAdoption>();
		if (_placedAdoption != nullptr)
		{
			_placedAdoption->RegisterConsumer(*this);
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
		if (const auto it{ _placedPrepared.find(entityRaw) }; it != _placedPrepared.end())
		{
			DiscardPlacedDelta(it->second);
			_placedPrepared.erase(it);
		}
		if (const auto placedIt{ _placedBodies.find(entityRaw) }; placedIt != _placedBodies.end())
		{
			std::vector<PhysicsBodyId> bodies{};
			for (const auto& [key, sector] : placedIt->second.sectors)
			{
				bodies.insert(bodies.end(), sector.bodies.begin(), sector.bodies.end());
			}
			_physics.DestroyBodies(Span<const PhysicsBodyId>{ bodies.data(), bodies.size() }, true);
			for (const PhysicsShapeKey& key : placedIt->second.shapeKeys)
			{
				_shapes.Release(key);
			}
			_placedBodies.erase(placedIt);
		}
	}

	GenerationPrepareState WorldPhysicsAttachment::PreparePlacedGeneration(const EntityHandle id, const ResPlacedInstances& next)
	{
		Entity* entity{ _world.GetEntity(id) };
		const PlacedInstancesComponent* component{ entity != nullptr ? entity->FindComponentByType<PlacedInstancesComponent>() : nullptr };
		if (component == nullptr || !component->CollisionEnabled())
		{
			return GenerationPrepareState::Ready; // 当たりを持たない = 準備するものが無い
		}
		const uint64_t raw{ static_cast<uint64_t>(id) };
		PlacedDelta& delta{ _placedPrepared[raw] };
		const auto bindingIt{ _placedBodies.find(raw) };
		const ResPlacedInstances* baseProduct{ bindingIt != _placedBodies.end() ? bindingIt->second.product : nullptr };
		const uint32_t baseGeneration{ bindingIt != _placedBodies.end() ? bindingIt->second.generation : 0u };
		if (delta.next.Get() == &next && delta.generation == next.Generation() && delta.baseProduct == baseProduct
			&& delta.baseGeneration == baseGeneration)
		{
			if (delta.state == GenerationPrepareState::Ready || delta.state == GenerationPrepareState::Failed)
			{
				return delta.state; // 冪等(準備済み / 失敗済み)
			}
			bool building{ false };
			for (const PhysicsShapeKey& key : delta.shapeKeys)
			{
				building = building || _shapes.Query(key).state == PhysicsShapeState::Building;
			}
			if (building)
			{
				return GenerationPrepareState::Preparing; // 形状の構築待ち(やり直さない)
			}
		}
		return BuildPlacedDelta(*entity, id, TResourcePtr<ResPlacedInstances>{ &next }, delta);
	}

	void WorldPhysicsAttachment::DiscardPlacedGeneration(const EntityHandle id)
	{
		if (const auto it{ _placedPrepared.find(static_cast<uint64_t>(id)) }; it != _placedPrepared.end())
		{
			DiscardPlacedDelta(it->second);
			_placedPrepared.erase(it);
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
		EnsureAdoptionRegistered();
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
		// 表示補間の履歴も今の物理の姿勢へ(同じ World で Play をやり直したとき、前回の最後の歩へ引き戻されない)。
		for (auto& [entityRaw, binding] : _bindings)
		{
			Vector3f position{};
			Quaternion rotation{};
			if (binding.dynamic && _physics.GetBodyTransform(binding.body, position, rotation))
			{
				binding.history.Reset(position, rotation);
			}
		}
		for (auto& [entityRaw, binding] : _characters)
		{
			binding.history.Reset(binding.character->GetPosition(), Quaternion::Identity);
		}
		WriteBackTransforms();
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
			CaptureStepPoses();                            // 表示補間の履歴は歩ごと(複数歩のフレームでも最後の 1 歩の前後)
			_accumulator -= _settings.fixedDeltaSeconds;
			++steps;
		}
		// ヒッチで積み過ぎた残りは捨てる(spiral of death 防止。以後のフレームは実時間から遅れてよい)。
		if (_accumulator >= _settings.fixedDeltaSeconds)
		{
			_accumulator = 0.0f;
		}
		WriteBackTransforms(); // 毎フレーム: 歩を進めないフレームも α が進む(直前 2 歩の補間を Transform へ)
	}

	namespace
	{
		// 表示補間の切り分け用(Docs/Design/PhysicsDisplayInterpolation.md D8)。0 = 最新の固定ステップの結果をそのまま見せる(従来)。
		CVarBool GCVarDisplayInterpolation{ u8"physics.DisplayInterpolation", true,
			u8"物理の固定ステップの間を描画で補間する: 0=Off(最新の歩をそのまま) 1=On。ゲームの状態には影響しない" };
	}

	float WorldPhysicsAttachment::DisplayAlpha() const noexcept
	{
		if (!_displayInterpolation || !GCVarDisplayInterpolation.Get() || _settings.fixedDeltaSeconds <= 0.0f)
		{
			return 1.0f; // 補間なし = 最新の歩
		}
		// α = 繰り越し時間 ÷ 固定刻み(0 ≤ α < 1)。余りが 0 でも特別扱いしない(「最新を見せる」特例は短いフレームで逆走する。§2)
		return (std::clamp)(_accumulator / _settings.fixedDeltaSeconds, 0.0f, 1.0f);
	}

	void WorldPhysicsAttachment::CaptureStepPoses()
	{
		for (auto& [entityRaw, binding] : _bindings)
		{
			if (!binding.dynamic)
			{
				continue;
			}
			if (!_physics.IsBodyActive(binding.body))
			{
				binding.history.Hold(); // スリープ中 = 動いていない(補間しない。復帰の最初の歩も飛ばない)
				continue;
			}
			Vector3f position{};
			Quaternion rotation{};
			if (_physics.GetBodyTransform(binding.body, position, rotation))
			{
				binding.history.Push(position, rotation);
				if (binding.queryBody.IsValid())
				{
					_physics.SetBodyTransform(binding.queryBody, position, rotation); // Query(Sensor)は solid の**物理の**姿勢に追従(補間しない)
				}
			}
		}
		for (auto& [entityRaw, binding] : _characters)
		{
			binding.history.Push(binding.character->GetPosition(), Quaternion::Identity);
		}
	}

	void WorldPhysicsAttachment::PoseHistory::Interpolate(const float alpha, Vector3f& outPosition, Quaternion& outRotation) const noexcept
	{
		outPosition = Vector3f::Lerp(prevPosition, currPosition, alpha);
		outRotation = Quaternion::Slerp(prevRotation, currRotation, alpha); // 短い方の弧を等速で(1 歩の間を一定の角速度で回す)
	}

	namespace
	{
		// 「変わった」のしきい値。静止した剛体は float の丸めで歩ごとに 1e-7 m 揺れ、α が変わるたびに補間値が 1 ulp 違う。
		// 見えない大きさは書かない(MarkChanged を撒かない)。**今の Transform の合成値**との差で見るので、親が動いて
		// ワールド姿勢がずれたときは書き直される(書いた値のキャッシュと比べると親の移動を取りこぼす)。
		constexpr float kWriteBackTranslationEpsilon{ 1.0e-5f }; // 0.01 mm
		constexpr float kWriteBackRotationEpsilon{ 1.0e-6f };    // 符号を合わせた成分差(約 2e-6 rad)

		[[nodiscard]] bool SameWorldTranslation(const Vector3f& a, const Vector3f& b) noexcept
		{
			return (a - b).LengthSquared() <= kWriteBackTranslationEpsilon * kWriteBackTranslationEpsilon;
		}

		[[nodiscard]] bool SameWorldRotation(const Quaternion& a, const Quaternion& b) noexcept
		{
			const float sign{ a.Dot(b) >= 0.0f ? 1.0f : -1.0f }; // q と -q は同じ回転
			return std::fabs(a.GetX() - sign * b.GetX()) <= kWriteBackRotationEpsilon
				&& std::fabs(a.GetY() - sign * b.GetY()) <= kWriteBackRotationEpsilon
				&& std::fabs(a.GetZ() - sign * b.GetZ()) <= kWriteBackRotationEpsilon
				&& std::fabs(a.GetW() - sign * b.GetW()) <= kWriteBackRotationEpsilon;
		}
	}

	void WorldPhysicsAttachment::WriteBackTransforms()
	{
		const float alpha{ DisplayAlpha() };
		for (const auto& [entityRaw, binding] : _bindings)
		{
			if (!binding.dynamic)
			{
				continue;
			}
			Vector3f position{};
			Quaternion rotation{};
			binding.history.Interpolate(binding.interpolate ? alpha : 1.0f, position, rotation); // 剛体ごとの Off = 最新の歩
			const WorldTransform current{ ComputeWorldTransform(_world, EntityHandle{ entityRaw }) };
			if (SameWorldTranslation(current.translation, position) && SameWorldRotation(current.rotation, rotation))
			{
				continue; // 見分けがつかない(スリープ中・Pause 中)= 書かない
			}
			WriteBackEntityTransform(EntityHandle{ entityRaw }, position, &rotation);
		}
		for (const auto& [entityRaw, binding] : _characters)
		{
			// キャラクターは直立固定(回転はゲームプレイの見た目 = 物理は書かない)。位置のみ書き戻す。
			Vector3f position{};
			Quaternion rotation{};
			binding.history.Interpolate(binding.interpolate ? alpha : 1.0f, position, rotation);
			if (SameWorldTranslation(ComputeWorldTransform(_world, EntityHandle{ entityRaw }).translation, position))
			{
				continue;
			}
			WriteBackEntityTransform(EntityHandle{ entityRaw }, position, nullptr);
		}
	}

	void WorldPhysicsAttachment::SnapCharacterTransform(const EntityHandle id, CharacterBinding& binding, const Vector3f& position)
	{
		binding.history.Reset(position, Quaternion::Identity); // 前の位置から滑らない
		WriteBackEntityTransform(id, position, nullptr);       // 次の Step を待たずに Transform も移す
	}

	bool WorldPhysicsAttachment::TryGetBodyPose(const EntityHandle id, Vector3f& outPosition, Quaternion& outRotation) const
	{
		const auto it{ _bindings.find(static_cast<uint64_t>(id)) };
		return it != _bindings.end() && it->second.body.IsValid()
			&& _physics.GetBodyTransform(it->second.body, outPosition, outRotation);
	}

	bool WorldPhysicsAttachment::TryGetQueryBodyPose(const EntityHandle id, Vector3f& outPosition, Quaternion& outRotation) const
	{
		const auto it{ _bindings.find(static_cast<uint64_t>(id)) };
		return it != _bindings.end() && it->second.queryBody.IsValid()
			&& _physics.GetBodyTransform(it->second.queryBody, outPosition, outRotation);
	}

	void WorldPhysicsAttachment::UpdateCharacters(float fixedDeltaSeconds)
	{
		// 移動のロジックは持たない: ゲームが決めた速度で解くだけ(重力・接地・ジャンプはゲーム層。CharacterPhysics.md §2)。
		for (auto& [entityRaw, binding] : _characters) // Entity の順(std::map)
		{
			binding.character->SetLinearVelocity(binding.velocity);
			binding.character->Update(fixedDeltaSeconds);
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

	bool WorldPhysicsAttachment::SetCharacterVelocity(EntityHandle id, const Vector3f& velocity)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		it->second.velocity = velocity;
		return true;
	}

	bool WorldPhysicsAttachment::TryGetCharacterState(EntityHandle id, CharacterState& outState) const
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		const PhysicsCharacter& character{ *it->second.character };
		outState.position = character.GetPosition();
		outState.velocity = character.GetLinearVelocity();
		outState.groundState = character.GetGroundState();
		outState.groundNormal = character.GetGroundNormal();
		outState.groundVelocity = character.GetGroundVelocity();
		return true;
	}

	bool WorldPhysicsAttachment::TeleportCharacter(EntityHandle id, const Vector3f& position)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		it->second.character->SetPosition(position);
		SnapCharacterTransform(id, it->second, position); // 次のステップを待たずに Transform も移す(前の位置から滑らない)
		return true;
	}

	std::vector<uint8_t> WorldPhysicsAttachment::SaveCharacterState(EntityHandle id) const
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		return it != _characters.end() ? it->second.character->SaveState() : std::vector<uint8_t>{};
	}

	bool WorldPhysicsAttachment::RestoreCharacterState(EntityHandle id, const Span<const uint8_t> bytes)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end() || !it->second.character->RestoreState(bytes))
		{
			return false;
		}
		it->second.velocity = it->second.character->GetLinearVelocity(); // 復元した速度で続ける
		SnapCharacterTransform(id, it->second, it->second.character->GetPosition());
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
