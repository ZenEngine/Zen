#include <ZnPhysics/PhysicsQueryScene.h>
#include "PhysicsWorldImpl.h" // 形状登録簿(PhysicsShapeId → RefConst<Shape>)と ToJph/FromJph
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cmath>
#include <vector>

namespace zen
{
	using physics_impl::FromJph;
	using physics_impl::ToJph;
	using physics_impl::ToJphQuat;

	struct PhysicsQueryScene::Impl final
	{
		struct Instance final
		{
			bool alive{ false };
			uint32_t layers{ 1u };
			uint64_t userId{ 0 };
			JPH::RefConst<JPH::Shape> shape{}; // スケール適用前(共有)。登録簿から消えても参照で生きる
			JPH::Vec3 position{ JPH::Vec3::sZero() }; // 形状原点(ボディ位置と同じ規約。COM ではない)
			JPH::Quat rotation{ JPH::Quat::sIdentity() };
			JPH::Vec3 scale{ JPH::Vec3::sOne() };
			JPH::AABox bounds{}; // ワールド AABB(広域判定用)
		};

		PhysicsWorld& shapeStore;
		std::vector<Instance> instances{};
		std::vector<uint32_t> freeList{}; // 再利用するインデックス
		uint32_t aliveCount{ 0 };

		explicit Impl(PhysicsWorld& store) : shapeStore{ store } {}

		/** インスタンスを Jolt の形状単位クエリ用に組む(COM 補正は TransformedShape 側)。 */
		[[nodiscard]] static JPH::TransformedShape MakeTransformed(const Instance& instance)
		{
			JPH::TransformedShape ts{ JPH::RVec3::sZero(), instance.rotation, instance.shape.GetPtr(), JPH::BodyID{} };
			ts.SetWorldTransform(instance.position, instance.rotation, instance.scale);
			return ts;
		}

		static void RefreshBounds(Instance& instance)
		{
			instance.bounds = MakeTransformed(instance).GetWorldSpaceBounds();
		}

		[[nodiscard]] Instance* Find(PhysicsQueryInstanceId id) noexcept
		{
			const uint32_t index{ id.value - 1 };
			if (!id.IsValid() || index >= instances.size() || !instances[index].alive)
			{
				return nullptr;
			}
			return &instances[index];
		}

		[[nodiscard]] static bool PassesFilter(const Instance& instance, const PhysicsQueryFilter& filter) noexcept
		{
			if ((instance.layers & filter.layerMask) == 0)
			{
				return false;
			}
			for (const uint64_t excluded : filter.excludeUserIds)
			{
				if (excluded == instance.userId)
				{
					return false;
				}
			}
			return true;
		}

		/** レイ(origin + t*dir, t∈[0,1]) と AABB のスラブ判定(広域)。 */
		[[nodiscard]] static bool RayOverlapsBox(const JPH::Vec3& origin, const JPH::Vec3& direction, const JPH::AABox& box) noexcept
		{
			float tMin{ 0.0f };
			float tMax{ 1.0f };
			for (int axis{ 0 }; axis < 3; ++axis)
			{
				const float o{ origin[axis] };
				const float d{ direction[axis] };
				const float lo{ box.mMin[axis] };
				const float hi{ box.mMax[axis] };
				if (std::fabs(d) < 1.0e-8f)
				{
					if (o < lo || o > hi)
					{
						return false;
					}
					continue;
				}
				float t0{ (lo - o) / d };
				float t1{ (hi - o) / d };
				if (t0 > t1)
				{
					const float tmp{ t0 };
					t0 = t1;
					t1 = tmp;
				}
				tMin = t0 > tMin ? t0 : tMin;
				tMax = t1 < tMax ? t1 : tMax;
				if (tMin > tMax)
				{
					return false;
				}
			}
			return true;
		}

		static void FillHit(const Instance& instance, uint32_t index, PhysicsQueryHit& outHit) noexcept
		{
			outHit.instance = PhysicsQueryInstanceId{ index + 1 };
			outHit.userId = instance.userId;
		}
	};

	PhysicsQueryScene::PhysicsQueryScene(PhysicsWorld& shapeStore)
		: _impl{ std::make_unique<Impl>(shapeStore) }
	{
	}

	PhysicsQueryScene::~PhysicsQueryScene() = default;

	PhysicsQueryInstanceId PhysicsQueryScene::Add(const PhysicsShapeId shape, const Vector3f& position,
		const Quaternion& rotation, const Vector3f& scale, const uint64_t userId, const uint32_t layers)
	{
		if (!shape.IsValid())
		{
			return PhysicsQueryInstanceId{};
		}
		const auto found{ _impl->shapeStore._impl->shapes.find(shape.value) };
		if (found == _impl->shapeStore._impl->shapes.end() || found->second.shape == nullptr)
		{
			return PhysicsQueryInstanceId{};
		}

		uint32_t index{ 0 };
		if (!_impl->freeList.empty())
		{
			index = _impl->freeList.back();
			_impl->freeList.pop_back();
		}
		else
		{
			index = static_cast<uint32_t>(_impl->instances.size());
			_impl->instances.emplace_back();
		}
		Impl::Instance& instance{ _impl->instances[index] };
		instance.alive = true;
		instance.layers = layers;
		instance.userId = userId;
		instance.shape = found->second.shape;
		instance.position = ToJph(position);
		instance.rotation = ToJphQuat(rotation);
		instance.scale = ToJph(scale);
		Impl::RefreshBounds(instance);
		++_impl->aliveCount;
		return PhysicsQueryInstanceId{ index + 1 };
	}

	bool PhysicsQueryScene::SetTransform(const PhysicsQueryInstanceId id, const Vector3f& position,
		const Quaternion& rotation, const Vector3f& scale)
	{
		Impl::Instance* instance{ _impl->Find(id) };
		if (instance == nullptr)
		{
			return false;
		}
		instance->position = ToJph(position);
		instance->rotation = ToJphQuat(rotation);
		instance->scale = ToJph(scale);
		Impl::RefreshBounds(*instance);
		return true;
	}

	bool PhysicsQueryScene::SetLayers(const PhysicsQueryInstanceId id, const uint32_t layers)
	{
		Impl::Instance* instance{ _impl->Find(id) };
		if (instance == nullptr)
		{
			return false;
		}
		instance->layers = layers;
		return true;
	}

	void PhysicsQueryScene::Remove(const PhysicsQueryInstanceId id)
	{
		Impl::Instance* instance{ _impl->Find(id) };
		if (instance == nullptr)
		{
			return;
		}
		instance->alive = false;
		instance->shape = nullptr;
		_impl->freeList.push_back(id.value - 1);
		--_impl->aliveCount;
	}

	void PhysicsQueryScene::Clear()
	{
		_impl->instances.clear();
		_impl->freeList.clear();
		_impl->aliveCount = 0;
	}

	uint32_t PhysicsQueryScene::InstanceCount() const noexcept
	{
		return _impl->aliveCount;
	}

	bool PhysicsQueryScene::CastRay(const Vector3f& origin, const Vector3f& direction, const float maxDistance,
		const PhysicsQueryFilter& filter, PhysicsQueryHit& outHit) const
	{
		if (maxDistance <= 0.0f)
		{
			return false;
		}
		const JPH::Vec3 jOrigin{ ToJph(origin) };
		const JPH::Vec3 jDirection{ ToJph(direction) * maxDistance };
		const JPH::RRayCast ray{ jOrigin, jDirection };

		// 面としてのレイキャスト: 三角形/凸ともに裏面を無視し、凸を「中身の詰まった体」として扱わない
		// (mTreatConvexAsSolid=false)。開始点が壁の内側でも fraction 0 で捕まらず、外へ抜ける裏面も当たらない。
		// 単発版 Shape::CastRay は両面ヒットなので使わない。collector は最小 fraction を全インスタンス越しに保持する。
		JPH::RayCastSettings settings{};
		settings.SetBackFaceMode(JPH::EBackFaceMode::IgnoreBackFaces);
		settings.mTreatConvexAsSolid = false;
		JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector{};
		const Impl::Instance* bestInstance{ nullptr };
		uint32_t bestIndex{ 0 };
		for (uint32_t index{ 0 }; index < _impl->instances.size(); ++index)
		{
			const Impl::Instance& instance{ _impl->instances[index] };
			if (!instance.alive || !Impl::PassesFilter(instance, filter)
				|| !Impl::RayOverlapsBox(jOrigin, jDirection, instance.bounds))
			{
				continue;
			}
			const bool hadHit{ collector.HadHit() };
			const float before{ hadHit ? collector.mHit.mFraction : 2.0f };
			Impl::MakeTransformed(instance).CastRay(ray, settings, collector);
			if (collector.HadHit() && (!hadHit || collector.mHit.mFraction < before))
			{
				bestInstance = &instance;
				bestIndex = index;
			}
		}
		if (bestInstance == nullptr || !collector.HadHit())
		{
			return false;
		}
		const JPH::RayCastResult& best{ collector.mHit };
		const JPH::RVec3 hitPosition{ ray.GetPointOnRay(best.mFraction) };
		Impl::FillHit(*bestInstance, bestIndex, outHit);
		outHit.fraction = best.mFraction;
		outHit.position = FromJph(hitPosition);
		outHit.normal = FromJph(Impl::MakeTransformed(*bestInstance).GetWorldSpaceSurfaceNormal(best.mSubShapeID2, hitPosition));
		return true;
	}

	bool PhysicsQueryScene::CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
		const Vector3f& direction, const float maxDistance, const PhysicsQueryFilter& filter,
		PhysicsQueryHit& outHit) const
	{
		if (maxDistance <= 0.0f)
		{
			return false;
		}
		// 凸半径は最小半辺の半分まで(小箱で Jolt がアサートしないように。PhysicsWorld の箱生成と同じ規則)。
		const JPH::Vec3 jHalf{ ToJph(halfExtents) };
		const float minHalf{ (std::min)({ jHalf.GetX(), jHalf.GetY(), jHalf.GetZ() }) };
		const float convexRadius{ (std::min)(JPH::cDefaultConvexRadius, minHalf * 0.5f) };
		const JPH::BoxShape box{ jHalf, convexRadius };
		const JPH::Vec3 jDirection{ ToJph(direction) * maxDistance };
		const JPH::RMat44 start{ JPH::RMat44::sRotationTranslation(ToJphQuat(rotation), ToJph(position)) };
		const JPH::RShapeCast cast{ JPH::RShapeCast::sFromWorldTransform(&box, JPH::Vec3::sOne(), start, jDirection) };

		// 広域: 開始 AABB と終了 AABB の合併。
		JPH::AABox swept{ cast.mShapeWorldBounds };
		swept.Encapsulate(JPH::AABox{ cast.mShapeWorldBounds.mMin + jDirection, cast.mShapeWorldBounds.mMax + jDirection });

		JPH::ShapeCastSettings settings{};
		settings.mReturnDeepestPoint = false;
		JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector{};
		const Impl::Instance* bestInstance{ nullptr };
		uint32_t bestIndex{ 0 };
		for (uint32_t index{ 0 }; index < _impl->instances.size(); ++index)
		{
			const Impl::Instance& instance{ _impl->instances[index] };
			if (!instance.alive || !Impl::PassesFilter(instance, filter) || !instance.bounds.Overlaps(swept))
			{
				continue;
			}
			const bool hadHit{ collector.HadHit() };
			const float before{ hadHit ? collector.mHit.mFraction : 2.0f };
			Impl::MakeTransformed(instance).CastShape(cast, settings, JPH::RVec3::sZero(), collector);
			if (collector.HadHit() && (!hadHit || collector.mHit.mFraction < before))
			{
				bestInstance = &instance;
				bestIndex = index;
			}
		}
		if (bestInstance == nullptr || !collector.HadHit())
		{
			return false;
		}
		const JPH::ShapeCastResult& hit{ collector.mHit };
		Impl::FillHit(*bestInstance, bestIndex, outHit);
		outHit.fraction = hit.mFraction;
		outHit.position = FromJph(hit.mContactPointOn2);
		// mPenetrationAxis = 相手(shape2)を押し出す向き(= 自分から相手へ)。面法線は逆向き。
		const JPH::Vec3 axis{ hit.mPenetrationAxis };
		outHit.normal = axis.LengthSq() > 1.0e-12f ? FromJph(-axis.Normalized()) : Vector3f{ 0.0f, 1.0f, 0.0f };
		return true;
	}
}
