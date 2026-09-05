#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace zen
{
	// WorldSubsystem の型キー用(フィールド登録なし=識別のみ)。ZenHeaderTool 管轄外(ZNCLASS ではない)ため手書き。
	ZEN_BEGIN_REFLECT_CLASS(WorldPhysicsAttachment)
	ZEN_END_REFLECT(WorldPhysicsAttachment)

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPhysicsIntegration, Info, All);

	namespace
	{
		/** collider + ワールドスケールから物理形状記述を作る(スケールは寸法へ焼き込み)。 */
		[[nodiscard]] bool BuildShapeDesc(const ColliderComponent& collider, const Vector3f& worldScale,
			PhysicsShapeDesc& outShape)
		{
			const Vector3f absScale{ std::fabs(worldScale.GetX()), std::fabs(worldScale.GetY()),
				std::fabs(worldScale.GetZ()) };
			if (const BoxColliderComponent* box{ Cast<const BoxColliderComponent>(&collider) })
			{
				outShape.type = PhysicsShapeType::Box;
				outShape.halfExtents = Vector3f{
					box->GetHalfExtents().GetX() * absScale.GetX(),
					box->GetHalfExtents().GetY() * absScale.GetY(),
					box->GetHalfExtents().GetZ() * absScale.GetZ() };
				return true;
			}
			if (const SphereColliderComponent* sphere{ Cast<const SphereColliderComponent>(&collider) })
			{
				outShape.type = PhysicsShapeType::Sphere;
				outShape.radius = sphere->GetRadius()
					* (std::max)({ absScale.GetX(), absScale.GetY(), absScale.GetZ() });
				return true;
			}
			if (const CapsuleColliderComponent* capsule{ Cast<const CapsuleColliderComponent>(&collider) })
			{
				outShape.type = PhysicsShapeType::Capsule;
				outShape.radius = capsule->GetRadius() * (std::max)(absScale.GetX(), absScale.GetZ());
				outShape.halfHeight = capsule->GetHalfHeight() * absScale.GetY();
				return true;
			}
			return false; // 未知の collider 派生(結線しない)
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
			_fixedTick.BindLambda([this](const TickInfo& info) { Step(info.deltaSeconds); });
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
		}
		_bindings.clear();
		for (const auto& [entityRaw, bodies] : _terrainBodies)
		{
			for (const PhysicsBodyId body : bodies)
			{
				_physics.DestroyBody(body);
			}
		}
		_terrainBodies.clear();
	}

	void WorldPhysicsAttachment::BindEntity(Entity& entity, EntityId id)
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
			CharacterBinding binding{};
			binding.character = std::make_unique<PhysicsCharacter>(_physics, desc);
			_characters.emplace(static_cast<uint64_t>(id), std::move(binding));
			return;
		}

		const ColliderComponent* collider{ entity.FindComponentByType<ColliderComponent>() };
		if (collider == nullptr)
		{
			// 明示 collider が無ければ地形(HeightField)→ メッシュ内包コリジョン(StaticMesh + collisionEnabled)を試す。
			if (!TryBindTerrain(entity, id))
			{
				(void)TryBindStaticMesh(entity, id);
			}
			return;
		}

		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		PhysicsBodyDesc desc{};
		if (!BuildShapeDesc(*collider, world.scale, desc.shape))
		{
			return;
		}
		desc.position = world.translation;
		desc.rotation = world.rotation;

		if (const RigidBodyComponent* rigidBody{ entity.FindComponentByType<RigidBodyComponent>() })
		{
			switch (rigidBody->GetMotionType())
			{
			case PhysicsBodyMotion::Static:    desc.motionType = PhysicsMotionType::Static; break;
			case PhysicsBodyMotion::Kinematic: desc.motionType = PhysicsMotionType::Kinematic; break;
			case PhysicsBodyMotion::Dynamic:   desc.motionType = PhysicsMotionType::Dynamic; break;
			}
			desc.massKg = rigidBody->GetMassKg();
			desc.friction = rigidBody->GetFriction();
			desc.restitution = rigidBody->GetRestitution();
		}
		// RigidBodyComponent 無し = Static コライダー(地形・床)。

		const PhysicsBodyId body{ _physics.CreateBody(desc) };
		if (!body.IsValid())
		{
			return;
		}
		_bindings.emplace(static_cast<uint64_t>(id),
			BodyBinding{ body, desc.motionType == PhysicsMotionType::Dynamic });
	}

	bool WorldPhysicsAttachment::TryBindStaticMesh(Entity& entity, EntityId id)
	{
		const StaticMeshComponent* meshComponent{ entity.FindComponentByType<StaticMeshComponent>() };
		if (meshComponent == nullptr || !meshComponent->IsCollisionEnabled()
			|| !meshComponent->Mesh().AssetId().IsValid())
		{
			return false; // メッシュ内包コリジョンの対象ではない
		}

		const ResStaticMesh* mesh{ meshComponent->Mesh().Get() };
		const RenderMeshView* view{ mesh != nullptr ? mesh->MeshData() : nullptr };
		// 「未ロード」判定は view の有無で行う(レンダー頂点は GPU 化後に evict され空になりうるが、
		// コリジョンデータ=payload の凸包と complex チャンクは常駐のまま読める)。
		if (view == nullptr)
		{
			// 未ロード/未解決(lazy 解決前)。Step() 冒頭で再試行する。
			_pendingMeshBindings.insert(static_cast<uint64_t>(id));
			return false;
		}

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
		// simple(cooked 凸包)があればそれを使う(動的ボディ可)。無ければ UseComplexAsSimple
		// (アセット明示 opt-in)のときだけトライメッシュ= Static 限定(Jolt 制約)。
		// どちらも無い = コリジョン無し(すり抜け。simple しかシミュレーションに使わない意味論)。
		const bool hasHulls{ !view->collisionHulls.empty() && !view->collisionHullPoints.empty() };
		const bool useComplex{ !hasHulls
			&& (view->collisionFlags & kCollisionFlagUseComplexAsSimple) != 0
			&& !view->complexPositions.empty() && !view->complexIndices.empty() };
		if (!hasHulls && !useComplex)
		{
			return false; // コリジョン未設定(凸包を生成するか Use Complex As Simple を立てる)
		}
		if (useComplex && motionType != PhysicsMotionType::Static)
		{
			ZEN_LOG(LogPhysicsIntegration, Warning,
				u8"メッシュ内包コリジョン: トライメッシュ(Use Complex As Simple)は Static 専用です。"
				u8"Kinematic/Dynamic はメッシュプレビューで凸包を生成してください(entity={Id})",
				static_cast<uint64_t>(id));
			return false;
		}

		const WorldTransform world{ ComputeWorldTransform(_world, id) };

		// desc は非所有ビュー = CreateBody 中に Jolt 側へコピーされるため、一時バッファはスコープ内で足りる。
		std::vector<Vector3f> positions;
		std::vector<uint32_t> hullOffsets;
		if (hasHulls)
		{
			positions.reserve(view->collisionHullPoints.size());
			for (const CollisionHullPoint& point : view->collisionHullPoints)
			{
				positions.emplace_back(point.x, point.y, point.z);
			}
			// 範囲テーブル → 連結 offset 配列(サイズ hullCount+1。cook が連結順で焼く契約)。
			hullOffsets.reserve(view->collisionHulls.size() + 1);
			for (const CollisionHullRange& range : view->collisionHulls)
			{
				hullOffsets.push_back(range.pointOffset);
			}
			const CollisionHullRange& last{ view->collisionHulls.back() };
			hullOffsets.push_back(last.pointOffset + last.pointCount);

			desc.shape.type = PhysicsShapeType::ConvexHull;
			desc.shape.points = positions.data();
			desc.shape.pointCount = static_cast<uint32_t>(positions.size());
			if (view->collisionHulls.size() > 1)
			{
				desc.shape.hullOffsets = hullOffsets.data();
				desc.shape.hullCount = static_cast<uint32_t>(view->collisionHulls.size());
			}
		}
		else
		{
			// cook が焼いた complex コリジョン専用トライメッシュ(位置 weld 済み。レンダー頂点は
			// GPU 化後に evict されるため使わない)。
			positions.reserve(view->complexPositions.size());
			for (const CollisionHullPoint& point : view->complexPositions)
			{
				positions.emplace_back(point.x, point.y, point.z);
			}
			desc.shape.type = PhysicsShapeType::Mesh;
			desc.shape.points = positions.data();
			desc.shape.pointCount = static_cast<uint32_t>(positions.size());
			desc.shape.indices = view->complexIndices.data();
			desc.shape.indexCount = static_cast<uint32_t>(view->complexIndices.size());
		}
		desc.shape.scale = Vector3f{ std::fabs(world.scale.GetX()), std::fabs(world.scale.GetY()),
			std::fabs(world.scale.GetZ()) };
		desc.motionType = motionType;
		desc.position = world.translation;
		desc.rotation = world.rotation;

		const PhysicsBodyId body{ _physics.CreateBody(desc) };
		if (!body.IsValid())
		{
			return false;
		}
		_bindings.emplace(static_cast<uint64_t>(id),
			BodyBinding{ body, desc.motionType == PhysicsMotionType::Dynamic });
		return true;
	}

	bool WorldPhysicsAttachment::TryBindTerrain(Entity& entity, EntityId id)
	{
		const TerrainComponent* terrainComponent{ entity.FindComponentByType<TerrainComponent>() };
		if (terrainComponent == nullptr || !terrainComponent->IsCollisionEnabled()
			|| !terrainComponent->Terrain().AssetId().IsValid())
		{
			return false;
		}
		const ResTerrain* terrain{ terrainComponent->Terrain().Get() };
		if (terrain == nullptr || !terrain->IsLoaded())
		{
			_pendingMeshBindings.insert(static_cast<uint64_t>(id)); // Step() 冒頭で再試行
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
		std::vector<PhysicsBodyId> bodies{};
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
			desc.rotation = Quaternion::Identity;
			const PhysicsBodyId body{ _physics.CreateBody(desc) };
			if (body.IsValid())
			{
				bodies.push_back(body);
			}
			++sector;
		}
		if (bodies.empty())
		{
			return false;
		}
		ZEN_LOG(LogPhysicsIntegration, Info, u8"Terrain コリジョンを結線: entity={Id} sectors={Count}",
			static_cast<uint64_t>(id), static_cast<uint32_t>(bodies.size()));
		_terrainBodies.emplace(static_cast<uint64_t>(id), std::move(bodies));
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
			const EntityId id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				BindEntity(*entity, id);
			}
		}
	}

	void WorldPhysicsAttachment::UnbindEntity(EntityId id)
	{
		_characters.erase(static_cast<uint64_t>(id));
		_pendingMeshBindings.erase(static_cast<uint64_t>(id));
		if (const auto terrainIt{ _terrainBodies.find(static_cast<uint64_t>(id)) }; terrainIt != _terrainBodies.end())
		{
			for (const PhysicsBodyId body : terrainIt->second)
			{
				_physics.DestroyBody(body);
			}
			_terrainBodies.erase(terrainIt);
		}
		const auto it{ _bindings.find(static_cast<uint64_t>(id)) };
		if (it == _bindings.end())
		{
			return;
		}
		_physics.DestroyBody(it->second.body);
		_bindings.erase(it);
	}

	void WorldPhysicsAttachment::Step(float deltaSeconds)
	{
		RetryPendingMeshBindings(); // メッシュロード待ちの結線を再試行(ロード完了で剛体が生える)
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
				WriteBackEntityTransform(EntityId{ entityRaw }, position, &rotation);
			}
		}
		for (const auto& [entityRaw, binding] : _characters)
		{
			// キャラクターは直立固定(回転はゲームプレイの見た目 = 物理は書かない)。位置のみ書き戻す。
			WriteBackEntityTransform(EntityId{ entityRaw }, binding.character->GetPosition(), nullptr);
		}
	}

	void WorldPhysicsAttachment::WriteBackEntityTransform(EntityId id, const Vector3f& position,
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
		const EntityId parent{ entity->GetParent() };
		if (!(parent == EntityId{}))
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

	bool WorldPhysicsAttachment::SetCharacterMoveVelocity(EntityId id, const Vector3f& horizontalVelocity)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		it->second.moveVelocity = Vector3f{ horizontalVelocity.GetX(), 0.0f, horizontalVelocity.GetZ() };
		return true;
	}

	bool WorldPhysicsAttachment::RequestCharacterJump(EntityId id, float jumpSpeed)
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		it->second.pendingJumpSpeed = (std::max)(jumpSpeed, 0.0f);
		return true;
	}

	bool WorldPhysicsAttachment::TryGetCharacterGroundState(EntityId id, PhysicsGroundState& outState) const
	{
		const auto it{ _characters.find(static_cast<uint64_t>(id)) };
		if (it == _characters.end())
		{
			return false;
		}
		outState = it->second.character->GetGroundState();
		return true;
	}

	void WorldPhysicsAttachment::OnEntityReady(EntityId id, Entity& entity)
	{
		BindEntity(entity, id);
	}

	void WorldPhysicsAttachment::OnEntityDestroyed(EntityId id, Entity& entity)
	{
		(void)entity;
		UnbindEntity(id);
	}

	void WorldPhysicsAttachment::OnComponentRemoving(EntityId id, Entity& entity, EntityComponent& component)
	{
		(void)entity;
		// collider/剛体/コントローラ/StaticMesh が外れた = 物理表現は無効(再結線は次の Ready/明示 Bind で)。
		if (Cast<ColliderComponent>(&component) != nullptr || Cast<RigidBodyComponent>(&component) != nullptr
			|| Cast<CharacterControllerComponent>(&component) != nullptr
			|| Cast<StaticMeshComponent>(&component) != nullptr)
		{
			UnbindEntity(id);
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
