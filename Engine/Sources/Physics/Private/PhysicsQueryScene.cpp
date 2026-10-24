#include <ZnPhysics/PhysicsQueryScene.h>
#include "PhysicsWorldImpl.h" // 形状登録簿(PhysicsShapeId → RefConst<Shape>)と ToJph/FromJph
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Geometry/AABox4.h>
#include <Jolt/Geometry/RayAABox.h>
#include <Jolt/Math/UVec4.h>
#include <Jolt/Math/Vec4.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

namespace zen
{
	using physics_impl::FromJph;
	using physics_impl::ToJph;
	using physics_impl::ToJphQuat;

	struct PhysicsQueryScene::Impl final
	{
		static constexpr uint32_t kNone{ 0xFFFFFFFFu };
		static constexpr uint32_t kLeafBit{ 0x80000000u }; // 子 id の最上位ビット = インスタンス(葉)。それ以外 = ノード index

		struct Instance final
		{
			bool alive{ false };
			uint32_t layers{ 1u };
			uint64_t userId{ 0 };
			PhysicsCollisionProfile profile{};
			JPH::RefConst<JPH::Shape> shape{}; // スケール適用前(共有)。登録簿から消えても参照で生きる
			JPH::Vec3 position{ JPH::Vec3::sZero() }; // 形状原点(ボディ位置と同じ規約。COM ではない)
			JPH::Quat rotation{ JPH::Quat::sIdentity() };
			JPH::Vec3 scale{ JPH::Vec3::sOne() };
			JPH::AABox bounds{}; // ワールド AABB(広域判定用)
			uint32_t leafNode{ kNone }; // 木の中の居場所(ノード index / 子スロット)。kNone = 木に載っていない
			uint32_t leafSlot{ 0 };
		};

		/**
		* 広域判定の 4 分木ノード。Jolt の StaticCompoundShape / QuadTree と同じ「子 4 つの AABB を SoA で持つ」形。
		* 判定は Jolt の RayAABox4 / AABox4VsBox(4 箱同時)。子が無いスロットは反転 AABB(min > max)で、
		* Jolt 側の判定が「無効な箱 = 不交差」として落とす。
		*/
		struct Node final
		{
			JPH::Vec4 minX, minY, minZ, maxX, maxY, maxZ;
			uint32_t child[4];
			uint32_t parent;
		};

		struct StackEntry final
		{
			uint32_t child;
			float distance; // レイのときは AABB 進入 t(方向は maxDistance 込みなので [0,1] が範囲内)。スイープは 0
		};

		PhysicsWorld& shapeStore;
		std::vector<Instance> instances{};
		std::vector<uint32_t> freeList{}; // 再利用するインデックス
		uint32_t aliveCount{ 0 };

		// 4 分木。Add で構造が変わったら treeDirty(次のクエリで組み直す)。SetTransform は葉と祖先を広げるだけ
		// (refit)。広げた回数が生存数を超えたら緩んだとみなして組み直す。Remove は葉スロットの無効化だけ。
		std::vector<Node> nodes{};
		uint32_t root{ kNone };
		bool treeDirty{ true };
		uint32_t widenCount{ 0 };
		std::vector<uint32_t> buildIndices{};
		std::vector<JPH::AABox> buildBounds{};
		std::vector<StackEntry> stack{};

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
			if (!PhysicsProfileAcceptsQuery(instance.profile, filter.channels))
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

		static void FillHit(const Instance& instance, uint32_t index, PhysicsQueryHit& outHit) noexcept
		{
			outHit.instance = PhysicsQueryInstanceId{ index + 1 };
			outHit.userId = instance.userId;
			outHit.objectChannel = instance.profile.objectChannel;
		}

		// ---- 木: ノード操作 ----

		static void SetLane(Node& node, const uint32_t slot, const JPH::AABox& box) noexcept
		{
			node.minX.mF32[slot] = box.mMin.GetX();
			node.minY.mF32[slot] = box.mMin.GetY();
			node.minZ.mF32[slot] = box.mMin.GetZ();
			node.maxX.mF32[slot] = box.mMax.GetX();
			node.maxY.mF32[slot] = box.mMax.GetY();
			node.maxZ.mF32[slot] = box.mMax.GetZ();
		}

		static void SetLaneInvalid(Node& node, const uint32_t slot) noexcept
		{
			node.minX.mF32[slot] = FLT_MAX;
			node.minY.mF32[slot] = FLT_MAX;
			node.minZ.mF32[slot] = FLT_MAX;
			node.maxX.mF32[slot] = -FLT_MAX;
			node.maxY.mF32[slot] = -FLT_MAX;
			node.maxZ.mF32[slot] = -FLT_MAX;
		}

		[[nodiscard]] static JPH::AABox GetLane(const Node& node, const uint32_t slot) noexcept
		{
			return JPH::AABox{ JPH::Vec3{ node.minX.mF32[slot], node.minY.mF32[slot], node.minZ.mF32[slot] },
				JPH::Vec3{ node.maxX.mF32[slot], node.maxY.mF32[slot], node.maxZ.mF32[slot] } };
		}

		[[nodiscard]] static Node MakeEmptyNode(const uint32_t parent) noexcept
		{
			Node node{};
			node.parent = parent;
			for (uint32_t slot{ 0 }; slot < 4; ++slot)
			{
				node.child[slot] = kNone;
				SetLaneInvalid(node, slot);
			}
			return node;
		}

		[[nodiscard]] static bool Contains(const JPH::AABox& outer, const JPH::AABox& inner) noexcept
		{
			return JPH::Vec3::sLessOrEqual(outer.mMin, inner.mMin).TestAllXYZTrue()
				&& JPH::Vec3::sLessOrEqual(inner.mMax, outer.mMax).TestAllXYZTrue();
		}

		// ---- 木: 構築 ----

		/** [begin,end) を中心座標の最長軸で二分する(空側ができたら個数で半分)。 */
		void Partition(const uint32_t begin, const uint32_t end, uint32_t& outMid) noexcept
		{
			JPH::AABox centers{};
			for (uint32_t i{ begin }; i < end; ++i)
			{
				centers.Encapsulate(buildBounds[i].GetCenter());
			}
			const JPH::Vec3 extent{ centers.GetSize() };
			const int axis{ extent.GetHighestComponentIndex() };
			const float split{ centers.GetCenter()[axis] };
			uint32_t lo{ begin };
			uint32_t hi{ end };
			while (lo < hi)
			{
				if (buildBounds[lo].GetCenter()[axis] < split)
				{
					++lo;
				}
				else
				{
					--hi;
					std::swap(buildIndices[lo], buildIndices[hi]);
					std::swap(buildBounds[lo], buildBounds[hi]);
				}
			}
			outMid = (lo == begin || lo == end) ? (begin + end) / 2 : lo;
		}

		void Partition4(const uint32_t begin, const uint32_t end, uint32_t (&outSplits)[5]) noexcept
		{
			outSplits[0] = begin;
			outSplits[4] = end;
			Partition(begin, end, outSplits[2]);
			Partition(begin, outSplits[2], outSplits[1]);
			Partition(outSplits[2], end, outSplits[3]);
		}

		/** buildIndices[begin,end) からノードを作って index を返す(再帰。nodes は伸びるので参照を跨がない)。 */
		[[nodiscard]] uint32_t BuildNode(const uint32_t begin, const uint32_t end, const uint32_t parent)
		{
			const uint32_t nodeIndex{ static_cast<uint32_t>(nodes.size()) };
			nodes.push_back(MakeEmptyNode(parent));

			uint32_t splits[5]{};
			const uint32_t count{ end - begin };
			if (count <= 4)
			{
				for (uint32_t i{ 0 }; i < 5; ++i)
				{
					splits[i] = (std::min)(begin + i, end);
				}
			}
			else
			{
				Partition4(begin, end, splits);
			}

			for (uint32_t slot{ 0 }; slot < 4; ++slot)
			{
				const uint32_t lo{ splits[slot] };
				const uint32_t hi{ splits[slot + 1] };
				if (lo == hi)
				{
					continue;
				}
				if (hi - lo == 1)
				{
					const uint32_t instanceIndex{ buildIndices[lo] };
					Instance& instance{ instances[instanceIndex] };
					instance.leafNode = nodeIndex;
					instance.leafSlot = slot;
					nodes[nodeIndex].child[slot] = kLeafBit | instanceIndex;
					SetLane(nodes[nodeIndex], slot, buildBounds[lo]);
					continue;
				}
				JPH::AABox bounds{};
				for (uint32_t i{ lo }; i < hi; ++i)
				{
					bounds.Encapsulate(buildBounds[i]);
				}
				const uint32_t child{ BuildNode(lo, hi, nodeIndex) };
				nodes[nodeIndex].child[slot] = child;
				SetLane(nodes[nodeIndex], slot, bounds);
			}
			return nodeIndex;
		}

		void Rebuild()
		{
			nodes.clear();
			root = kNone;
			widenCount = 0;
			treeDirty = false;
			buildIndices.clear();
			buildBounds.clear();
			for (uint32_t index{ 0 }; index < instances.size(); ++index)
			{
				Instance& instance{ instances[index] };
				instance.leafNode = kNone;
				if (instance.alive)
				{
					buildIndices.push_back(index);
					buildBounds.push_back(instance.bounds);
				}
			}
			if (buildIndices.empty())
			{
				return;
			}
			nodes.reserve(buildIndices.size() / 2 + 4);
			root = BuildNode(0, static_cast<uint32_t>(buildIndices.size()), kNone);
		}

		void EnsureTree()
		{
			if (treeDirty)
			{
				Rebuild();
			}
		}

		// ---- 木: 差分 ----

		/** 姿勢変更後: 葉の AABB を書き直し、収まらなくなった祖先を広げる(縮めない)。 */
		void RefitLeaf(Instance& instance) noexcept
		{
			if (treeDirty || instance.leafNode == kNone)
			{
				return;
			}
			SetLane(nodes[instance.leafNode], instance.leafSlot, instance.bounds);
			JPH::AABox box{ instance.bounds };
			uint32_t current{ instance.leafNode };
			while (true)
			{
				const uint32_t parentIndex{ nodes[current].parent };
				if (parentIndex == kNone)
				{
					break;
				}
				Node& parent{ nodes[parentIndex] };
				uint32_t slot{ 0 };
				while (slot < 3 && parent.child[slot] != current)
				{
					++slot;
				}
				JPH::AABox lane{ GetLane(parent, slot) };
				if (Contains(lane, box))
				{
					break;
				}
				lane.Encapsulate(box);
				SetLane(parent, slot, lane);
				box = lane;
				current = parentIndex;
			}
			if (++widenCount > aliveCount)
			{
				treeDirty = true; // 緩みすぎ。次のクエリで組み直す
			}
		}

		void DetachLeaf(Instance& instance) noexcept
		{
			if (!treeDirty && instance.leafNode != kNone)
			{
				Node& node{ nodes[instance.leafNode] };
				node.child[instance.leafSlot] = kNone;
				SetLaneInvalid(node, instance.leafSlot);
			}
			instance.leafNode = kNone;
		}

		// ---- 木: 走査 ----

		/**
		* レイで木を降りる。近い子から訪ねる(スタックへ遠い順に積む)。collector の早期打ち切り fraction より
		* 遠い AABB は捨てる。葉ごとに visitLeaf(index, instance) を呼ぶ。
		*/
		template <class VisitLeaf>
		void WalkRay(const JPH::Vec3& origin, const JPH::Vec3& direction, const JPH::CastRayCollector& collector,
			VisitLeaf&& visitLeaf)
		{
			if (root == kNone)
			{
				return;
			}
			const JPH::RayInvDirection invDirection{ direction };
			stack.clear();
			stack.push_back(StackEntry{ root, 0.0f });
			while (!stack.empty())
			{
				const StackEntry entry{ stack.back() };
				stack.pop_back();
				if (entry.distance >= collector.GetEarlyOutFraction())
				{
					continue;
				}
				if ((entry.child & kLeafBit) != 0)
				{
					const uint32_t index{ entry.child & ~kLeafBit };
					visitLeaf(index, instances[index]);
					continue;
				}
				const Node& node{ nodes[entry.child] };
				const JPH::Vec4 distance{ JPH::RayAABox4(origin, invDirection, node.minX, node.minY, node.minZ,
					node.maxX, node.maxY, node.maxZ) };
				StackEntry sorted[4]{};
				uint32_t count{ 0 };
				for (uint32_t slot{ 0 }; slot < 4; ++slot)
				{
					const uint32_t child{ node.child[slot] };
					const float d{ distance.mF32[slot] };
					if (child == kNone || d >= collector.GetEarlyOutFraction())
					{
						continue;
					}
					// 遠い順(降順)に並べる = 近いものがスタックの上に来る
					uint32_t at{ count };
					while (at > 0 && sorted[at - 1].distance < d)
					{
						sorted[at] = sorted[at - 1];
						--at;
					}
					sorted[at] = StackEntry{ child, d };
					++count;
				}
				for (uint32_t i{ 0 }; i < count; ++i)
				{
					stack.push_back(sorted[i]);
				}
			}
		}

		/** AABB 重なりで木を降りる(順序なし)。 */
		template <class VisitLeaf>
		void WalkBox(const JPH::AABox& box, const JPH::CastShapeCollector& collector, VisitLeaf&& visitLeaf)
		{
			if (root == kNone)
			{
				return;
			}
			stack.clear();
			stack.push_back(StackEntry{ root, 0.0f });
			while (!stack.empty())
			{
				const StackEntry entry{ stack.back() };
				stack.pop_back();
				if (collector.ShouldEarlyOut())
				{
					break;
				}
				if ((entry.child & kLeafBit) != 0)
				{
					const uint32_t index{ entry.child & ~kLeafBit };
					visitLeaf(index, instances[index]);
					continue;
				}
				const Node& node{ nodes[entry.child] };
				const JPH::UVec4 overlap{ JPH::AABox4VsBox(box, node.minX, node.minY, node.minZ, node.maxX, node.maxY, node.maxZ) };
				for (uint32_t slot{ 0 }; slot < 4; ++slot)
				{
					const uint32_t child{ node.child[slot] };
					if (child != kNone && overlap[slot] != 0)
					{
						stack.push_back(StackEntry{ child, 0.0f });
					}
				}
			}
		}
	};

	PhysicsQueryScene::PhysicsQueryScene(PhysicsWorld& shapeStore)
		: _impl{ std::make_unique<Impl>(shapeStore) }
	{
	}

	PhysicsQueryScene::~PhysicsQueryScene() = default;

	PhysicsQueryInstanceId PhysicsQueryScene::Add(const PhysicsShapeId shape, const Vector3f& position,
		const Quaternion& rotation, const Vector3f& scale, const uint64_t userId, const uint32_t layers,
		const PhysicsCollisionProfile& profile)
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
		instance.profile = profile;
		instance.shape = found->second.shape;
		instance.position = ToJph(position);
		instance.rotation = ToJphQuat(rotation);
		instance.scale = ToJph(scale);
		instance.leafNode = Impl::kNone;
		Impl::RefreshBounds(instance);
		++_impl->aliveCount;
		_impl->treeDirty = true; // 挿入は組み直しで扱う(編集操作の合間に 1 回)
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
		_impl->RefitLeaf(*instance);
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

	bool PhysicsQueryScene::SetProfile(const PhysicsQueryInstanceId id, const PhysicsCollisionProfile& profile)
	{
		Impl::Instance* instance{ _impl->Find(id) };
		if (instance == nullptr)
		{
			return false;
		}
		instance->profile = profile;
		return true;
	}

	void PhysicsQueryScene::Remove(const PhysicsQueryInstanceId id)
	{
		Impl::Instance* instance{ _impl->Find(id) };
		if (instance == nullptr)
		{
			return;
		}
		_impl->DetachLeaf(*instance);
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
		_impl->nodes.clear();
		_impl->root = Impl::kNone;
		_impl->treeDirty = true;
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
		_impl->EnsureTree();
		const JPH::Vec3 jOrigin{ ToJph(origin) };
		const JPH::Vec3 jDirection{ ToJph(direction) * maxDistance };
		const JPH::RRayCast ray{ jOrigin, jDirection };

		// 面としてのレイキャスト: 三角形/凸ともに裏面を無視し、凸を「中身の詰まった体」として扱わない
		// (mTreatConvexAsSolid=false)。開始点が壁の内側でも fraction 0 で捕まらず、外へ抜ける裏面も当たらない。
		// 単発版 Shape::CastRay は両面ヒットなので使わない。collector は最小 fraction を全インスタンス越しに保持し、
		// その fraction が木の枝刈り(これより遠い AABB は見ない)にもなる。
		JPH::RayCastSettings settings{};
		settings.SetBackFaceMode(JPH::EBackFaceMode::IgnoreBackFaces);
		settings.mTreatConvexAsSolid = false;
		JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector{};
		const Impl::Instance* bestInstance{ nullptr };
		uint32_t bestIndex{ 0 };
		_impl->WalkRay(jOrigin, jDirection, collector, [&](const uint32_t index, const Impl::Instance& instance)
		{
			if (!Impl::PassesFilter(instance, filter))
			{
				return;
			}
			const bool hadHit{ collector.HadHit() };
			const float before{ hadHit ? collector.mHit.mFraction : 2.0f };
			Impl::MakeTransformed(instance).CastRay(ray, settings, collector);
			if (collector.HadHit() && (!hadHit || collector.mHit.mFraction < before))
			{
				bestInstance = &instance;
				bestIndex = index;
			}
		});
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
		_impl->EnsureTree();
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
		_impl->WalkBox(swept, collector, [&](const uint32_t index, const Impl::Instance& instance)
		{
			if (!Impl::PassesFilter(instance, filter))
			{
				return;
			}
			const bool hadHit{ collector.HadHit() };
			const float before{ hadHit ? collector.mHit.mFraction : 2.0f };
			Impl::MakeTransformed(instance).CastShape(cast, settings, JPH::RVec3::sZero(), collector);
			if (collector.HadHit() && (!hadHit || collector.mHit.mFraction < before))
			{
				bestInstance = &instance;
				bestIndex = index;
			}
		});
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
