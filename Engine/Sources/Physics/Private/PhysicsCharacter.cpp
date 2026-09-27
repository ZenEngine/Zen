#include <ZnPhysics/PhysicsCharacter.h>
#include "PhysicsWorldImpl.h"
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
ZEN_THIRD_PARTY_INCLUDES_END

namespace zen
{
	using namespace physics_impl;

	struct PhysicsCharacter::Impl final
	{
		PhysicsWorld::Impl* world{ nullptr };            // 非所有(world が先に生きている契約)
		JPH::Ref<JPH::CharacterVirtual> character{};
		PhysicsCollisionProfile profile{};               // 相手選び(Block の相手だけを壁/床にする)
	};

	PhysicsCharacter::PhysicsCharacter(PhysicsWorld& world, const PhysicsCharacterDesc& desc)
		: _impl{ std::make_unique<Impl>() }
	{
		_impl->world = world._impl.get();

		JPH::CharacterVirtualSettings settings{};
		settings.mShape = new JPH::CapsuleShape(desc.halfHeight, desc.radius); // 原点=カプセル中心
		settings.mMaxSlopeAngle = JPH::DegreesToRadians(desc.maxSlopeDegrees);
		settings.mMass = desc.massKg;
		settings.mMaxStrength = desc.maxPushForceN;
		settings.mUp = JPH::Vec3::sAxisY();
		// 接地判定に使う下端球(カプセル中心から -halfHeight が円柱下端、その下 radius が最下点)。
		settings.mSupportingVolume = JPH::Plane{ JPH::Vec3::sAxisY(), -(desc.halfHeight + desc.radius * 0.5f) };
		_impl->profile = desc.profile;
		_impl->character = new JPH::CharacterVirtual(&settings, ToJph(desc.position),
			JPH::Quat::sIdentity(), 0, &_impl->world->system);
	}

	PhysicsCharacter::~PhysicsCharacter() = default;

	void PhysicsCharacter::SetLinearVelocity(const Vector3f& velocity)
	{
		_impl->character->SetLinearVelocity(ToJph(velocity));
	}

	Vector3f PhysicsCharacter::GetLinearVelocity() const
	{
		return FromJph(_impl->character->GetLinearVelocity());
	}

	void PhysicsCharacter::Update(float fixedDeltaSeconds)
	{
		// ExtendedUpdate = 通常 update + 接地吸着(stick to floor)+ 階段昇り(walk stairs)。
		// 設定は Jolt 既定(StickToFloorStepDown/WalkStairsStepUp とも 0.3〜0.4m 相当)。
		JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings{};
		PhysicsWorld::Impl& world{ *_impl->world };
		// 相手選び: 運動クラスは Moving(全クラスと)、プロファイルの関係が Block の相手だけ(Overlap/Ignore は通り抜ける)。
		const ProfileObjectLayerFilter layerFilter{ world.profiles, ObjectLayers::Moving, _impl->profile };
		_impl->character->ExtendedUpdate(fixedDeltaSeconds, world.system.GetGravity(), updateSettings,
			world.system.GetDefaultBroadPhaseLayerFilter(MakeObjectLayer(ObjectLayers::Moving, 0)),
			layerFilter,
			{}, {}, world.tempAllocator);
	}

	Vector3f PhysicsCharacter::GetPosition() const
	{
		return FromJph(_impl->character->GetPosition());
	}

	void PhysicsCharacter::SetPosition(const Vector3f& position)
	{
		_impl->character->SetPosition(ToJph(position));
	}

	PhysicsGroundState PhysicsCharacter::GetGroundState() const
	{
		switch (_impl->character->GetGroundState())
		{
		case JPH::CharacterVirtual::EGroundState::OnGround:      return PhysicsGroundState::OnGround;
		case JPH::CharacterVirtual::EGroundState::OnSteepGround: return PhysicsGroundState::OnSteepGround;
		case JPH::CharacterVirtual::EGroundState::NotSupported:  return PhysicsGroundState::NotSupported;
		case JPH::CharacterVirtual::EGroundState::InAir:
		default:                                                 return PhysicsGroundState::InAir;
		}
	}

	Vector3f PhysicsCharacter::GetGroundNormal() const
	{
		if (GetGroundState() == PhysicsGroundState::InAir)
		{
			return Vector3f{ 0.0f, 1.0f, 0.0f };
		}
		return FromJph(_impl->character->GetGroundNormal());
	}
}
