#pragma once
// PhysicsWorld の内部実装(モジュール Private 共有)。PhysicsWorld.cpp と PhysicsCharacter.cpp が
// 使う。Jolt 型はこのヘッダごと Private に閉じる(公開ヘッダへ出さない契約)。
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <unordered_map>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/Jolt.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/Shape.h> // 共有形状の登録簿(RefConst<Shape>)
ZEN_THIRD_PARTY_INCLUDES_END

namespace zen
{
	namespace physics_impl
	{
		//--- レイヤ構成(3 層)。Static 同士は衝突しない、Moving は全てと衝突する、Query(Sensor)は Moving とだけ
		//    対を作る(Static/Query とは作らない = 検出専用。Collision.md D12)。 ---
		namespace ObjectLayers
		{
			constexpr JPH::ObjectLayer NonMoving{ 0 };
			constexpr JPH::ObjectLayer Moving{ 1 };
			constexpr JPH::ObjectLayer Query{ 2 };
			constexpr JPH::uint Count{ 3 };
		}
		namespace BroadPhaseLayers
		{
			constexpr JPH::BroadPhaseLayer NonMoving{ 0 };
			constexpr JPH::BroadPhaseLayer Moving{ 1 };
			constexpr JPH::BroadPhaseLayer Query{ 2 };
			constexpr JPH::uint Count{ 3 };
		}

		[[nodiscard]] inline bool LayersCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) noexcept
		{
			if (a == ObjectLayers::Moving || b == ObjectLayers::Moving)
			{
				return true; // Moving は全てと(Query とも=検出)
			}
			return false; // NonMoving/Query 同士・NonMoving×Query は対を作らない
		}

		class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface
		{
		public:
			JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }
			JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override
			{
				return layer == ObjectLayers::NonMoving ? BroadPhaseLayers::NonMoving
					: layer == ObjectLayers::Query ? BroadPhaseLayers::Query : BroadPhaseLayers::Moving;
			}
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
			const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override
			{
				return layer == BroadPhaseLayers::NonMoving ? "NonMoving" : layer == BroadPhaseLayers::Query ? "Query" : "Moving";
			}
#endif
		};

		class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
		{
		public:
			bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const override
			{
				// BroadPhase レイヤは ObjectLayer と 1:1 なので同じ規則。
				return LayersCollide(layer, static_cast<JPH::ObjectLayer>(broadPhase.GetValue()));
			}
		};

		class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
		{
		public:
			bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override
			{
				return LayersCollide(a, b);
			}
		};

		//--- zen 型 ⇄ JPH 型変換。 ---
		[[nodiscard]] inline JPH::Vec3 ToJph(const Vector3f& v) noexcept { return { v.GetX(), v.GetY(), v.GetZ() }; }
		/**
		* Jolt は単位四元数を要求し、許容誤差(1e-5)を外れると IsNormalized アサートでブレークする(デバッガ無しだとプロセスが落ちる)。
		* エディタの回転編集や親子変換の合成で長さはわずかにずれるので、Jolt へ渡す唯一の入口でここで正規化する。
		* 長さがほぼ 0(未初期化・壊れた値)は単位回転に倒す。
		*/
		[[nodiscard]] inline JPH::Quat ToJphQuat(const Quaternion& q) noexcept
		{
			const JPH::Quat raw{ q.GetX(), q.GetY(), q.GetZ(), q.GetW() };
			const float lengthSq{ raw.LengthSq() };
			if (!(lengthSq > 1.0e-12f)) // NaN もここで弾く
			{
				return JPH::Quat::sIdentity();
			}
			return raw.Normalized();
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

		/** 共有形状の登録簿(PhysicsShapeId.value → スケール適用前 Shape)。Collision.md D6。 */
		struct SharedShape final
		{
			JPH::RefConst<JPH::Shape> shape{};
			PhysicsShapeType type{ PhysicsShapeType::Box };
		};
		std::unordered_map<uint32_t, SharedShape> shapes{};
		uint32_t nextShapeId{ 1 }; // 0 = 無効
	};
}
