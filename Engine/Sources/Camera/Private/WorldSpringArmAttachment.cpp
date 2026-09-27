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
		* アームの向き: 親を継ぐ軸はワールド回転、継がない軸はこの Entity のローカル回転(UE の bInheritPitch/Yaw/Roll)。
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
		for (auto& [raw, state] : _states)
		{
			state.seen = false;
		}
		for (Entity& entity : GetWorld().Entities())
		{
			if (entity.FindComponentByType<SpringArmComponent>() == nullptr)
			{
				continue;
			}
			const EntityHandle id{ entity.GetId() };
			ArmState& state{ _states[static_cast<uint64_t>(id)] };
			state.seen = true;
			UpdateArm(entity, id, state, deltaSeconds);
		}
		// コンポーネントが外れた/Entity が消えたアームの状態を捨てる(observer で拾えない経路の保険)。
		for (auto it{ _states.begin() }; it != _states.end();)
		{
			it = it->second.seen ? std::next(it) : _states.erase(it);
		}
	}

	void WorldSpringArmAttachment::UpdateArm(Entity& entity, const EntityHandle id, ArmState& state, const float deltaSeconds)
	{
		const SpringArmComponent* arm{ entity.FindComponentByType<SpringArmComponent>() };
		const TransformComponent* transform{ entity.FindComponentByType<TransformComponent>() };
		if (arm == nullptr || transform == nullptr)
		{
			return;
		}
		World& world{ GetWorld() };
		const WorldTransform armWorld{ ComputeWorldTransform(world, id) };

		// 1. 根元と向き(ラグはワールド空間で。初回はスナップ)。
		const Vector3f targetOrigin{ armWorld.translation + arm->TargetOffset() };
		const Quaternion targetRotation{ ResolveArmRotation(*arm, armWorld.rotation, transform->GetLocalRotation()) };
		if (!state.initialized)
		{
			state.laggedOrigin = targetOrigin;
			state.laggedRotation = targetRotation;
			state.initialized = true;
		}
		Vector3f origin{ targetOrigin };
		if (arm->EnableCameraLag())
		{
			origin = Vector3f::Lerp(state.laggedOrigin, targetOrigin, LagAlpha(arm->CameraLagSpeed(), deltaSeconds));
			if (arm->CameraLagMaxDistance() > 0.0f)
			{
				const Vector3f lag{ origin - targetOrigin };
				const float distance{ lag.Length() };
				if (distance > arm->CameraLagMaxDistance())
				{
					origin = targetOrigin + lag * (arm->CameraLagMaxDistance() / distance);
				}
			}
		}
		Quaternion rotation{ targetRotation };
		if (arm->EnableCameraRotationLag())
		{
			rotation = Quaternion::Nlerp(state.laggedRotation, targetRotation, LagAlpha(arm->CameraRotationLagSpeed(), deltaSeconds));
		}
		state.laggedOrigin = origin;
		state.laggedRotation = rotation;

		// 2. 先端 = 根元から後方(Forward = -Z の反対)へ長さぶん + アーム空間の SocketOffset。
		const Vector3f back{ rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
		Vector3f endpoint{ origin + back * arm->TargetArmLength() + rotation.RotateVector(arm->SocketOffset()) };

		// 3. 衝突 probe: 根元→先端へ球をスイープし、当たれば手前へ(ProbeChannel のトレース = 相手の応答が Block の物だけ)。
		if (arm->DoCollisionTest() && arm->ProbeSize() > 0.0f)
		{
			if (WorldPhysicsAttachment* physics{ world.Subsystems().Get<WorldPhysicsAttachment>() })
			{
				const Vector3f sweep{ endpoint - origin };
				const float distance{ sweep.Length() };
				if (distance > kPositionEpsilon)
				{
					PhysicsQueryChannelFilter filter{};
					filter.traceChannel = arm->ProbeChannel();
					PhysicsRayHit hit{};
					if (physics->Physics().CastSphere(origin, arm->ProbeSize(), sweep * (1.0f / distance), distance, filter, hit))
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
