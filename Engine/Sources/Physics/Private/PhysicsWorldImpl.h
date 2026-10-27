#pragma once
// PhysicsWorld の内部実装(モジュール Private 共有)。PhysicsWorld.cpp と PhysicsCharacter.cpp が
// 使う。Jolt 型はこのヘッダごと Private に閉じる(公開ヘッダへ出さない契約)。
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <unordered_map>
#include <vector>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/Jolt.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/Shape.h> // 共有形状の登録簿(RefConst<Shape>)
#include <Jolt/Physics/Collision/ContactListener.h> // Overlap 応答の対を sensor 接触にする
#include <Jolt/Physics/Collision/ObjectLayer.h>      // ObjectLayerFilter(クエリ側の相手選び)
#include <Jolt/Physics/Body/Body.h>                  // Body::GetObjectLayer(ContactListener)
ZEN_THIRD_PARTY_INCLUDES_END

namespace zen
{
	namespace physics_impl
	{
		//--- レイヤ構成。Jolt の ObjectLayer(16bit)を「運動クラス(上位 2bit)+ 衝突プロファイル slot(下位 14bit)」に
		//    分ける(Docs/Design/CollisionChannels.md)。
		//    運動クラス(3 種)は従来どおり: Static 同士は対を作らない、Moving は全てと、Query(Sensor)は Moving とだけ
		//    (Static/Query とは作らない = 検出専用。Collision.md D12)。BroadPhase レイヤはこのクラスと 1:1。
		//    プロファイル slot は CollisionProfileTable が付番する(同じ種別チャネル+応答表 = 同じ slot)。
		//    対の可否 = クラス規則 AND 双方の応答が Ignore でない。応答が Overlap の対は ContactListener が
		//    接触を sensor 扱いに切り替える(検出はするが押し返さない)。 ---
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

		constexpr uint32_t kLayerClassShift{ 14u };
		constexpr uint32_t kLayerSlotMask{ (1u << kLayerClassShift) - 1u }; // 16384 プロファイル
		static_assert(JPH_OBJECT_LAYER_BITS == 16, "ObjectLayer の分割は 16bit 前提");

		[[nodiscard]] constexpr JPH::ObjectLayer MakeObjectLayer(uint32_t layerClass, uint32_t profileSlot) noexcept
		{
			return static_cast<JPH::ObjectLayer>((layerClass << kLayerClassShift) | (profileSlot & kLayerSlotMask));
		}
		[[nodiscard]] constexpr uint32_t LayerClassOf(JPH::ObjectLayer layer) noexcept
		{
			return static_cast<uint32_t>(layer) >> kLayerClassShift;
		}
		[[nodiscard]] constexpr uint32_t LayerSlotOf(JPH::ObjectLayer layer) noexcept
		{
			return static_cast<uint32_t>(layer) & kLayerSlotMask;
		}

		[[nodiscard]] inline bool LayerClassesCollide(uint32_t a, uint32_t b) noexcept
		{
			if (a == ObjectLayers::Moving || b == ObjectLayers::Moving)
			{
				return true; // Moving は全てと(Query とも=検出)
			}
			return false; // NonMoving/Query 同士・NonMoving×Query は対を作らない
		}

		/**
		* 衝突プロファイルの登録簿(slot ⇄ PhysicsCollisionProfile)。slot 0 = 既定(チャネル 0・全 Block)。
		* ゲームスレッドで Intern(ボディ生成)、Step 中はフィルタ/ContactListener が Get で読むだけ
		* (Jolt はシングルスレッド JobSystem = 並行しない)。
		*/
		class CollisionProfileTable final
		{
		public:
			CollisionProfileTable() { _profiles.push_back(PhysicsCollisionProfile{}); }

			[[nodiscard]] uint32_t Intern(const PhysicsCollisionProfile& profile)
			{
				for (uint32_t i{ 0 }; i < _profiles.size(); ++i)
				{
					if (_profiles[i] == profile)
					{
						return i;
					}
				}
				if (_profiles.size() > kLayerSlotMask)
				{
					return 0; // 枯渇(16384 種類)。既定へ倒す(実用上到達しない)
				}
				_profiles.push_back(profile);
				return static_cast<uint32_t>(_profiles.size() - 1);
			}

			[[nodiscard]] const PhysicsCollisionProfile& Get(uint32_t slot) const noexcept
			{
				return slot < _profiles.size() ? _profiles[slot] : _profiles[0];
			}
			[[nodiscard]] const PhysicsCollisionProfile& OfLayer(JPH::ObjectLayer layer) const noexcept
			{
				return Get(LayerSlotOf(layer));
			}

		private:
			std::vector<PhysicsCollisionProfile> _profiles{};
		};

		class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface
		{
		public:
			JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }
			JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override
			{
				const uint32_t layerClass{ LayerClassOf(layer) };
				return layerClass == ObjectLayers::NonMoving ? BroadPhaseLayers::NonMoving
					: layerClass == ObjectLayers::Query ? BroadPhaseLayers::Query : BroadPhaseLayers::Moving;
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
				// BroadPhase レイヤは運動クラスと 1:1(プロファイルは見ない = 粗い側は保守的)。
				return LayerClassesCollide(LayerClassOf(layer), static_cast<uint32_t>(broadPhase.GetValue()));
			}
		};

		class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
		{
		public:
			explicit ObjectLayerPairFilterImpl(const CollisionProfileTable& profiles) noexcept : _profiles{ &profiles } {}
			bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override
			{
				if (!LayerClassesCollide(LayerClassOf(a), LayerClassOf(b)))
				{
					return false;
				}
				return CombineCollisionResponses(_profiles->OfLayer(a), _profiles->OfLayer(b))
					!= PhysicsCollisionResponse::Ignore;
			}

		private:
			const CollisionProfileTable* _profiles;
		};

		/** Overlap 応答の対を「触れるが押し返さない」にする(Jolt の接触単位 sensor)。 */
		class CollisionProfileContactListener final : public JPH::ContactListener
		{
		public:
			explicit CollisionProfileContactListener(const CollisionProfileTable& profiles) noexcept : _profiles{ &profiles } {}
			void OnContactAdded(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold&,
				JPH::ContactSettings& settings) override
			{
				Apply(body1, body2, settings);
			}
			void OnContactPersisted(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold&,
				JPH::ContactSettings& settings) override
			{
				Apply(body1, body2, settings);
			}

		private:
			void Apply(const JPH::Body& body1, const JPH::Body& body2, JPH::ContactSettings& settings) const noexcept
			{
				if (CombineCollisionResponses(_profiles->OfLayer(body1.GetObjectLayer()), _profiles->OfLayer(body2.GetObjectLayer()))
					== PhysicsCollisionResponse::Overlap)
				{
					settings.mIsSensor = true;
				}
			}
			const CollisionProfileTable* _profiles;
		};

		/** クエリ側の ObjectLayer フィルタ: 運動クラスの規則 + 自分のプロファイルとの関係が Block(押し返す相手だけ)。 */
		class ProfileObjectLayerFilter final : public JPH::ObjectLayerFilter
		{
		public:
			ProfileObjectLayerFilter(const CollisionProfileTable& profiles, uint32_t selfClass,
				const PhysicsCollisionProfile& self) noexcept
				: _profiles{ &profiles }, _selfClass{ selfClass }, _self{ self } {}
			bool ShouldCollide(JPH::ObjectLayer layer) const override
			{
				return LayerClassesCollide(_selfClass, LayerClassOf(layer))
					&& CombineCollisionResponses(_self, _profiles->OfLayer(layer)) == PhysicsCollisionResponse::Block;
			}

		private:
			const CollisionProfileTable* _profiles;
			uint32_t _selfClass;
			PhysicsCollisionProfile _self;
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
		physics_impl::CollisionProfileTable profiles{};
		physics_impl::BroadPhaseLayerMap broadPhaseLayers{};
		physics_impl::ObjectVsBroadPhaseFilter objectVsBroadPhase{};
		physics_impl::ObjectLayerPairFilterImpl objectLayerPairs{ profiles };
		physics_impl::CollisionProfileContactListener contactListener{ profiles };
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

		/**
		* CreateBody(parts) で**複合**にしたボディの部品数(BodyID の index+sequence → 部品数。無ければ 1 = 単体)。
		* 形状だけからは「部品の複合」と「1 部品が複合形状(複数ハルの凸包)」を見分けられないので、ここで覚える。
		*/
		std::unordered_map<uint32_t, uint32_t> partCounts{};

		/**
		* ボディの部品 partIndex の形と、その**重心**のワールド変換(問い合わせに渡す形)。ボディのロックは戻る前に外す
		* (呼び手がこの後に NarrowPhaseQuery を回せる)。無効 / 部品が無い = false。
		*/
		[[nodiscard]] bool ResolveBodyPart(JPH::BodyID id, uint32_t partIndex, JPH::RefConst<JPH::Shape>& outShape,
			JPH::RMat44& outCenterOfMassTransform) const;
		/** ヒットのサブシェイプ ID → 部品番号(複合でなければ 0)。 */
		[[nodiscard]] uint32_t PartIndexOf(JPH::BodyID id, JPH::SubShapeID subShapeId) const;
	};
}
