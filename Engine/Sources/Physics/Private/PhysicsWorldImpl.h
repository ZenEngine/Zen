#pragma once
// PhysicsWorld の内部実装(モジュール Private 共有)。PhysicsWorld.cpp と PhysicsCharacter.cpp が
// 使う。Jolt 型はこのヘッダごと Private に閉じる(公開ヘッダへ出さない契約)。
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/Jolt.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
ZEN_THIRD_PARTY_INCLUDES_END

namespace zen
{
	namespace physics_impl
	{
		//--- レイヤ構成(MVP: 2 層)。Static は互いに衝突しない、Moving は全てと衝突する。 ---
		namespace ObjectLayers
		{
			constexpr JPH::ObjectLayer NonMoving{ 0 };
			constexpr JPH::ObjectLayer Moving{ 1 };
			constexpr JPH::uint Count{ 2 };
		}
		namespace BroadPhaseLayers
		{
			constexpr JPH::BroadPhaseLayer NonMoving{ 0 };
			constexpr JPH::BroadPhaseLayer Moving{ 1 };
			constexpr JPH::uint Count{ 2 };
		}

		class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface
		{
		public:
			JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }
			JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override
			{
				return layer == ObjectLayers::NonMoving ? BroadPhaseLayers::NonMoving : BroadPhaseLayers::Moving;
			}
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
			const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override
			{
				return layer == BroadPhaseLayers::NonMoving ? "NonMoving" : "Moving";
			}
#endif
		};

		class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
		{
		public:
			bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const override
			{
				// Static 同士は衝突しない。それ以外は全部衝突。
				return !(layer == ObjectLayers::NonMoving && broadPhase == BroadPhaseLayers::NonMoving);
			}
		};

		class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
		{
		public:
			bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override
			{
				return !(a == ObjectLayers::NonMoving && b == ObjectLayers::NonMoving);
			}
		};

		//--- zen 型 ⇄ JPH 型変換。 ---
		[[nodiscard]] inline JPH::Vec3 ToJph(const Vector3f& v) noexcept { return { v.GetX(), v.GetY(), v.GetZ() }; }
		[[nodiscard]] inline JPH::Quat ToJphQuat(const Quaternion& q) noexcept
		{
			return { q.GetX(), q.GetY(), q.GetZ(), q.GetW() };
		}
		[[nodiscard]] inline Vector3f FromJph(JPH::Vec3Arg v) noexcept { return { v.GetX(), v.GetY(), v.GetZ() }; }
		[[nodiscard]] inline Quaternion FromJphQuat(JPH::QuatArg q) noexcept
		{
			return { q.GetX(), q.GetY(), q.GetZ(), q.GetW() };
		}

		// PhysicsBodyId(0=無効)⇄ JPH::BodyID(0xffffffff=無効・0 は有効)。+1 オフセットで表現を揃える。
		[[nodiscard]] inline PhysicsBodyId ToId(JPH::BodyID id) noexcept
		{
			return PhysicsBodyId{ id.GetIndexAndSequenceNumber() + 1 };
		}
		[[nodiscard]] inline JPH::BodyID FromId(PhysicsBodyId id) noexcept
		{
			return JPH::BodyID{ id.value - 1 };
		}
	}

	struct PhysicsWorld::Impl final
	{
		// 宣言順=初期化順・破棄は逆順。system が参照する interface 群を先に置く。
		physics_impl::BroadPhaseLayerMap broadPhaseLayers{};
		physics_impl::ObjectVsBroadPhaseFilter objectVsBroadPhase{};
		physics_impl::ObjectLayerPairFilterImpl objectLayerPairs{};
		JPH::TempAllocatorImpl tempAllocator{ 10 * 1024 * 1024 }; // Step 中の一時領域(10MB)
		// MVP はシングルスレッド実行(決定的・TaskSystem と競合しない)。並列化は JobSystem を
		// TaskSystem アダプタへ差し替える(将来)。
		JPH::JobSystemSingleThreaded jobSystem{ JPH::cMaxPhysicsJobs };
		JPH::PhysicsSystem system{};
	};
}
