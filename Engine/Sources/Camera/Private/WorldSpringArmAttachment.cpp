#include <ZnCamera/WorldSpringArmAttachment.h>
#include <ZnCamera/SpringArmComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Gameplay/WorldGameClock.h> // WorldDeltaSeconds(ラグの時間はワールド時間)
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnCore/Reflection/Cast.h>

#include <cmath>
#include <vector>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldSpringArmAttachment)
	ZEN_END_REFLECT(WorldSpringArmAttachment)

	namespace
	{
		constexpr float kPositionEpsilon{ 1.0e-5f };
		constexpr float kRotationEpsilon{ 1.0e-6f };

		/** 指数減衰の追従率(1 - e^{-speed·dt})。speed ≤ 0 = 即追従。 */
		[[nodiscard]] float LagAlpha(const float speed, const float deltaSeconds) noexcept
		{
			if (speed <= 0.0f || deltaSeconds <= 0.0f)
			{
				return speed <= 0.0f ? 1.0f : 0.0f;
			}
			return 1.0f - std::exp(-speed * deltaSeconds);
		}

		[[nodiscard]] bool SameTransform(const WorldTransform& a, const Vector3f& translation, const Quaternion& rotation) noexcept
		{
			return (a.translation - translation).LengthSquared() <= kPositionEpsilon * kPositionEpsilon
				&& std::fabs(a.rotation.Dot(rotation)) >= 1.0f - kRotationEpsilon;
		}

		/**
		* アームの向き: 親を継ぐ軸(InheritPitch / Yaw / Roll = true)はワールド回転、継がない軸はこの Entity のローカル回転。
		* 全部継ぐ(既定)ならワールド回転そのまま。
		*/
		[[nodiscard]] Quaternion ResolveArmRotation(const SpringArmComponent& arm, const Quaternion& world, const Quaternion& local)
		{
			if (arm.InheritPitch() && arm.InheritYaw() && arm.InheritRoll())
			{
				return world;
			}
			const Vector3f worldEuler{ world.ToEulerZXYEx() }; // x = pitch / y = yaw / z = roll
			const Vector3f localEuler{ local.ToEulerZXYEx() };
			return Quaternion::FromEulerZXYEx(
				arm.InheritPitch() ? worldEuler.GetX() : localEuler.GetX(),
				arm.InheritYaw() ? worldEuler.GetY() : localEuler.GetY(),
				arm.InheritRoll() ? worldEuler.GetZ() : localEuler.GetZ());
		}
	}

	WorldSpringArmAttachment::WorldSpringArmAttachment(World& world, TickScheduler* tickScheduler)
		: WorldSubsystem{ world }
	{
		GetWorld().AddObserver(*this);
		if (tickScheduler != nullptr)
		{
			// Update 位相・priority 200 = ゲームロジック(0)と物理の書き戻し(WorldPhysicsAttachment = 100)の後。
			// カメラ Director(PreRender)より前に子(カメラ Entity)の transform が確定する。
			_tick.BindLambda([this](const TickInfo& info)
				{ Update(WorldDeltaSeconds(GetWorld(), info.deltaSeconds)); });
			_tick.SetGroup(TickGroup::Update);
			_tick.SetPriority(200);
			_tick.SetDebugName(u8"SpringArm");
			tickScheduler->Register(_tick);
		}
	}

	WorldSpringArmAttachment::~WorldSpringArmAttachment()
	{
		GetWorld().RemoveObserver(*this); // tick は TickFunction の RAII が解除する
	}

	void WorldSpringArmAttachment::Update(const float deltaSeconds)
	{
		World& world{ GetWorld() };
		// World の型索引(Docs/Design/WorldTypeIndex.md)で SpringArm だけを追加順に回す(Entity 数に依存しない)。
		// Range はこの関数内で使い切り、走査中に AddComponent / Destroy* / CreateEntity はしない。
		for (SpringArmComponent* arm : world.ComponentsOf<SpringArmComponent>())
		{
			Entity* entity{ world.GetEntity(arm->GetOwner()) }; // 索引に居る = owner は生きている(破棄の erase 直前に外れる)
			if (entity == nullptr || arm != entity->FindComponentByType<SpringArmComponent>())
			{
				// ラグ状態は Entity 単位なので、同じ Entity の 2 個目以降は処理しない(FindComponentByType と同じ個体を選ぶ。
				// DisallowMultiple は Entity::AddComponent では検査されないので頼らない)。
				continue;
			}
			const EntityHandle id{ entity->GetId() };
			UpdateArm(*entity, *arm, id, _states[static_cast<uint64_t>(id)], deltaSeconds);
		}
		// ラグ状態の後始末は観測者(OnEntityDestroyed / OnComponentRemoving)だけで行う。コンポーネントが World から出る経路は
		// Entity::DestroyComponentImmediate(NotifyComponentRemoving)と World::DestroyEntityImmediate(OnEntityDestroyed)の
		// 2 点で、どちらも無条件に観測者へ配るので、ここで _states を走査して消すスイープは持たない。
	}

	void WorldSpringArmAttachment::UpdateArm(Entity& entity, const SpringArmComponent& arm, const EntityHandle id, ArmState& state, const float deltaSeconds)
	{
		const TransformComponent* transform{ entity.FindComponentByType<TransformComponent>() };
		if (transform == nullptr)
		{
			return; // RequireComponent = TransformComponent なので通常は無い(外された直後の 1 フレームだけ)
		}
		World& world{ GetWorld() };
		const WorldTransform armWorld{ ComputeWorldTransform(world, id) };

		// 1. 根元と向き(ラグはワールド空間で。初回はスナップ)。
		const Vector3f targetOrigin{ armWorld.translation + arm.TargetOffset() };
		const Quaternion targetRotation{ ResolveArmRotation(arm, armWorld.rotation, transform->GetLocalRotation()) };
		if (!state.initialized)
		{
			state.laggedOrigin = targetOrigin;
			state.laggedRotation = targetRotation;
			state.initialized = true;
		}
		Vector3f origin{ targetOrigin };
		if (arm.EnableCameraLag())
		{
			origin = Vector3f::Lerp(state.laggedOrigin, targetOrigin, LagAlpha(arm.CameraLagSpeed(), deltaSeconds));
			if (arm.CameraLagMaxDistance() > 0.0f)
			{
				const Vector3f lag{ origin - targetOrigin };
				const float distance{ lag.Length() };
				if (distance > arm.CameraLagMaxDistance())
				{
					origin = targetOrigin + lag * (arm.CameraLagMaxDistance() / distance);
				}
			}
		}
		Quaternion rotation{ targetRotation };
		if (arm.EnableCameraRotationLag())
		{
			rotation = Quaternion::Nlerp(state.laggedRotation, targetRotation, LagAlpha(arm.CameraRotationLagSpeed(), deltaSeconds));
		}
		state.laggedOrigin = origin;
		state.laggedRotation = rotation;

		// 2. 先端 = 根元から後方(Forward = -Z の反対)へ長さぶん + アーム空間の SocketOffset。
		const Vector3f back{ rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
		Vector3f endpoint{ origin + back * arm.TargetArmLength() + rotation.RotateVector(arm.SocketOffset()) };

		// 3. 衝突 probe: 根元→先端へ球をスイープし、当たれば手前へ(ProbeChannel のトレース = 相手の応答が Block の物だけ)。
		if (arm.DoCollisionTest() && arm.ProbeSize() > 0.0f)
		{
			if (WorldPhysicsAttachment* physics{ world.Subsystems().Get<WorldPhysicsAttachment>() })
			{
				const Vector3f sweep{ endpoint - origin };
				const float distance{ sweep.Length() };
				if (distance > kPositionEpsilon)
				{
					PhysicsQueryChannelFilter filter{};
					filter.traceChannel = arm.ProbeChannel();
					PhysicsRayHit hit{};
					if (physics->Physics().CastSphere(origin, arm.ProbeSize(), sweep * (1.0f / distance), distance, filter, hit))
					{
						endpoint = origin + sweep * hit.fraction; // 球の中心が止まる位置(表面から probe 半径ぶん手前)
					}
				}
			}
		}

		// 4. 直接の子 Entity 群を先端へ(ワールド → アーム Entity の子としてのローカルへ逆合成。スケールは子のまま)。
		const WorldTransform endpointWorld{ endpoint, rotation, Vector3f{ 1.0f, 1.0f, 1.0f } };
		const std::vector<EntityHandle> children{ entity.GetChildren() }; // SetLocalTransform 中の変更通知に備えてコピー
		for (const EntityHandle child : children)
		{
			Entity* childEntity{ world.GetEntity(child) };
			TransformComponent* childTransform{ childEntity != nullptr ? childEntity->FindComponentByType<TransformComponent>() : nullptr };
			if (childTransform == nullptr)
			{
				continue;
			}
			const WorldTransform childLocal{ ToLocalTransform(armWorld, endpointWorld) };
			const WorldTransform current{ childTransform->GetLocalTranslation(), childTransform->GetLocalRotation(), childTransform->GetLocalScale() };
			if (SameTransform(current, childLocal.translation, childLocal.rotation))
			{
				continue; // 変化なし = MarkChanged を撒かない(描画 flush を毎フレーム起こさない)
			}
			childTransform->SetLocalTransform(childLocal.translation, childLocal.rotation, childTransform->GetLocalScale());
		}
	}

	void WorldSpringArmAttachment::OnEntityDestroyed(const EntityHandle id, Entity& /*entity*/)
	{
		_states.erase(static_cast<uint64_t>(id));
	}

	void WorldSpringArmAttachment::OnComponentRemoving(const EntityHandle id, Entity& /*entity*/, EntityComponent& component)
	{
		if (Cast<SpringArmComponent>(&component) != nullptr)
		{
			_states.erase(static_cast<uint64_t>(id));
		}
	}
}

// この TU の静的登録子を消させないリンクアンカー(CameraModule.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(CameraWorldSpringArmAttachment)
