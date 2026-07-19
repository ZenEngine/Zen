#include "PhysicsWorldImpl.h"
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPhysics, Info, All);

	using namespace physics_impl;

	namespace
	{
		void JoltTrace(const char* format, ...)
		{
			char buffer[1024];
			va_list args;
			va_start(args, format);
			(void)std::vsnprintf(buffer, sizeof(buffer), format, args);
			va_end(args);
			ZEN_LOG(LogPhysics, Info, u8"[Jolt] {Message}", reinterpret_cast<const char8_t*>(buffer));
		}

#ifdef JPH_ENABLE_ASSERTS
		bool JoltAssertFailed(const char* expression, const char* message, const char* file, JPH::uint line)
		{
			ZEN_LOG(LogPhysics, Error, u8"[Jolt assert] {Expr} ({Msg}) at {File}:{Line}",
				reinterpret_cast<const char8_t*>(expression),
				reinterpret_cast<const char8_t*>(message != nullptr ? message : ""),
				reinterpret_cast<const char8_t*>(file), line);
			return true; // ブレークする
		}
#endif

		/**
		* Jolt のプロセス全体初期化(allocator/Factory/型登録)。最初の PhysicsWorld 生成時に 1 回。
		* 解放はしない(プロセス寿命。Factory の leak はシャットダウン時のみで無害)。
		* 注: 既定 allocator(malloc)を使う。Jolt 型は本 DLL 内に閉じるため cross-module 解放は起きない。
		*/
		void EnsureJoltInitialized()
		{
			static const bool initialized{ []
			{
				JPH::RegisterDefaultAllocator();
				JPH::Trace = &JoltTrace;
				JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = &JoltAssertFailed;)
				JPH::Factory::sInstance = new JPH::Factory();
				JPH::RegisterTypes();
				return true;
			}() };
			(void)initialized;
		}

		/** 形状を生成する(失敗 = nullptr)。凸半径は最小半辺の半分まで自動で縮める(小箱対策)。 */
		[[nodiscard]] JPH::RefConst<JPH::Shape> CreateShape(const PhysicsShapeDesc& desc)
		{
			JPH::ShapeSettings::ShapeResult result;
			switch (desc.type)
			{
			case PhysicsShapeType::Box:
			{
				const float minHalf{ (std::min)({ desc.halfExtents.GetX(), desc.halfExtents.GetY(),
					desc.halfExtents.GetZ() }) };
				const float convexRadius{ (std::min)(JPH::cDefaultConvexRadius, minHalf * 0.5f) };
				JPH::BoxShapeSettings settings{ ToJph(desc.halfExtents), convexRadius };
				result = settings.Create();
				break;
			}
			case PhysicsShapeType::Sphere:
			{
				JPH::SphereShapeSettings settings{ desc.radius };
				result = settings.Create();
				break;
			}
			case PhysicsShapeType::Capsule:
			{
				JPH::CapsuleShapeSettings settings{ desc.halfHeight, desc.radius };
				result = settings.Create();
				break;
			}
			default:
				return nullptr;
			}
			if (result.HasError())
			{
				ZEN_LOG(LogPhysics, Error, u8"形状の生成に失敗: {Error}",
					reinterpret_cast<const char8_t*>(result.GetError().c_str()));
				return nullptr;
			}
			return result.Get();
		}
	}

	PhysicsWorld::PhysicsWorld(const PhysicsWorldDesc& desc)
	{
		EnsureJoltInitialized();
		_impl = std::make_unique<Impl>();
		_impl->system.Init(desc.maxBodies, 0, desc.maxBodyPairs, desc.maxContactConstraints,
			_impl->broadPhaseLayers, _impl->objectVsBroadPhase, _impl->objectLayerPairs);
		_impl->system.SetGravity(ToJph(desc.gravity));
	}

	PhysicsWorld::~PhysicsWorld() = default;

	PhysicsBodyId PhysicsWorld::CreateBody(const PhysicsBodyDesc& desc)
	{
		const JPH::RefConst<JPH::Shape> shape{ CreateShape(desc.shape) };
		if (shape == nullptr)
		{
			return PhysicsBodyId{};
		}

		const JPH::EMotionType motionType{
			desc.motionType == PhysicsMotionType::Static ? JPH::EMotionType::Static
			: desc.motionType == PhysicsMotionType::Kinematic ? JPH::EMotionType::Kinematic
			: JPH::EMotionType::Dynamic };
		const JPH::ObjectLayer layer{ desc.motionType == PhysicsMotionType::Static
			? ObjectLayers::NonMoving : ObjectLayers::Moving };

		JPH::BodyCreationSettings settings{ shape, ToJph(desc.position), ToJphQuat(desc.rotation),
			motionType, layer };
		settings.mFriction = desc.friction;
		settings.mRestitution = desc.restitution;
		if (desc.massKg > 0.0f && desc.motionType == PhysicsMotionType::Dynamic)
		{
			settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
			settings.mMassPropertiesOverride.mMass = desc.massKg;
		}

		JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ bodies.CreateAndAddBody(settings,
			desc.activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate) };
		if (id.IsInvalid())
		{
			ZEN_LOG(LogPhysics, Error, u8"剛体の生成に失敗(maxBodies 超過の可能性)");
			return PhysicsBodyId{};
		}
		return ToId(id);
	}

	void PhysicsWorld::DestroyBody(PhysicsBodyId body)
	{
		if (!body.IsValid())
		{
			return;
		}
		JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ FromId(body) };
		bodies.RemoveBody(id);
		bodies.DestroyBody(id);
	}

	void PhysicsWorld::SetBodyTransform(PhysicsBodyId body, const Vector3f& position, const Quaternion& rotation)
	{
		if (!body.IsValid())
		{
			return;
		}
		_impl->system.GetBodyInterface().SetPositionAndRotation(
			FromId(body), ToJph(position), ToJphQuat(rotation), JPH::EActivation::Activate);
	}

	bool PhysicsWorld::GetBodyTransform(PhysicsBodyId body, Vector3f& outPosition, Quaternion& outRotation) const
	{
		if (!body.IsValid())
		{
			return false;
		}
		const JPH::BodyLockRead lock{ _impl->system.GetBodyLockInterface(), FromId(body) };
		if (!lock.Succeeded())
		{
			return false;
		}
		const JPH::Body& joltBody{ lock.GetBody() };
		outPosition = FromJph(joltBody.GetPosition());
		outRotation = FromJphQuat(joltBody.GetRotation());
		return true;
	}

	bool PhysicsWorld::IsBodyActive(PhysicsBodyId body) const
	{
		if (!body.IsValid())
		{
			return false;
		}
		return _impl->system.GetBodyInterface().IsActive(FromId(body));
	}

	void PhysicsWorld::Step(float fixedDeltaSeconds, int collisionSteps)
	{
		const JPH::EPhysicsUpdateError error{ _impl->system.Update(
			fixedDeltaSeconds, collisionSteps, &_impl->tempAllocator, &_impl->jobSystem) };
		if (error != JPH::EPhysicsUpdateError::None)
		{
			// 容量系エラー(manifold/body pair あふれ)。落とさずログ(絵の破綻はあってもクラッシュしない)。
			ZEN_LOG(LogPhysics, Warning, u8"PhysicsSystem::Update エラー: {Code}", static_cast<uint32_t>(error));
		}
	}

	bool PhysicsWorld::CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
		PhysicsRayHit& outHit) const
	{
		const JPH::RRayCast ray{ ToJph(origin), ToJph(direction) * maxDistance };
		JPH::RayCastResult hit;
		if (!_impl->system.GetNarrowPhaseQuery().CastRay(ray, hit))
		{
			return false;
		}
		outHit.body = ToId(hit.mBodyID);
		outHit.fraction = hit.mFraction;
		const JPH::RVec3 hitPosition{ ray.GetPointOnRay(hit.mFraction) };
		outHit.position = FromJph(hitPosition);
		// 面法線は body lock 越しに形状から引く(ロック失敗 = 既定の上向きのまま)。
		const JPH::BodyLockRead lock{ _impl->system.GetBodyLockInterface(), hit.mBodyID };
		if (lock.Succeeded())
		{
			outHit.normal = FromJph(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPosition));
		}
		return true;
	}

	Vector3f PhysicsWorld::Gravity() const noexcept
	{
		return physics_impl::FromJph(_impl->system.GetGravity());
	}

	uint32_t PhysicsWorld::BodyCount() const noexcept
	{
		return _impl->system.GetNumBodies();
	}
}

// この TU の静的登録子(ログカテゴリ)を消させないリンクアンカー。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(PhysicsPhysicsWorld)
