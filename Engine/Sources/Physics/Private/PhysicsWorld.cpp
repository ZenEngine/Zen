#include <ZnPhysics/PhysicsWorld.h>
#include "PhysicsWorldImpl.h"
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <utility>

ZEN_THIRD_PARTY_INCLUDES_START
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ShapeCast.h>              // CastSphere(球のスイープ)
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h> // ClosestHitCollisionCollector / AllHitCollisionCollector
#include <Jolt/Physics/Collision/CollideShape.h>           // CollideBodyPart(重なりの問い合わせ)
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h> // チャネルフィルタ付きレイキャスト
#include <Jolt/Physics/Body/BodyLock.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <unordered_map>
#include <vector>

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
			// true = Jolt が __debugbreak する。デバッガ無しでは即プロセス終了になるので、アタッチ中だけ止める
			// (それ以外はログを残して続行 = Jolt 側の既定の防御経路へ戻す)。
			return PlatformMisc::IsDebuggerPresent();
		}
#endif

		/**
		* Jolt のプロセス全体初期化(allocator/Factory/型登録)。最初の PhysicsWorld 生成時に 1 回。
		* 解放はしない(プロセス寿命。Factory の leak はシャットダウン時のみで無害)。
		* allocator は Zen の Memory::Allocate(Tag::Physics)へ向ける(mimalloc バックエンド + タグ付き追跡に乗せる)。
		* Memory::* は Core の単一入口なので、Jolt 型が DLL 境界を跨いでも解放は安全。
		*/
		void EnsureJoltInitialized()
		{
			static const bool initialized{ []
			{
				// RegisterDefaultAllocator() の代わりにフックを直接差し替える(Jolt は JPH_DISABLE_CUSTOM_ALLOCATOR 未定義でビルド)。
				// Jolt の非整列 Allocate は 16 バイト整列を仮定するので、既定整列(__STDCPP_DEFAULT_NEW_ALIGNMENT__=16)で確保する。
				JPH::Allocate = [](size_t size) -> void*
				{
					return Memory::Allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Physics);
				};
				JPH::Reallocate = [](void* block, size_t /*oldSize*/, size_t newSize) -> void*
				{
					return Memory::Reallocate(block, newSize, __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Physics);
				};
				JPH::Free = [](void* block) { Memory::Deallocate(block); };
				JPH::AlignedAllocate = [](size_t size, size_t alignment) -> void*
				{
					return Memory::Allocate(size, alignment, Memory::Tag::Physics);
				};
				JPH::AlignedFree = [](void* block) { Memory::Deallocate(block); };

				JPH::Trace = &JoltTrace;
				JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = &JoltAssertFailed;)
				JPH::Factory::sInstance = new JPH::Factory();
				JPH::RegisterTypes();
				return true;
			}() };
			(void)initialized;
		}

		/** 単一凸包の settings を作る(点は範囲 [first, last))。 */
		[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateConvexHull(
			const PhysicsShapeDesc& desc, uint32_t first, uint32_t last)
		{
			JPH::Array<JPH::Vec3> points;
			points.reserve(last - first);
			for (uint32_t i = first; i < last; ++i)
			{
				points.push_back(ToJph(desc.points[i]));
			}
			JPH::ConvexHullShapeSettings settings{ points };
			return settings.Create();
		}

		/** 凸包(単一 or 複合)を生成する。 */
		[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateConvexHullSet(const PhysicsShapeDesc& desc)
		{
			if (desc.points == nullptr || desc.pointCount < 4)
			{
				JPH::ShapeSettings::ShapeResult result;
				result.SetError("ConvexHull: points が不足(4 点以上必要)");
				return result;
			}
			const uint32_t hullCount{ desc.hullOffsets != nullptr ? desc.hullCount : 1u };
			if (hullCount <= 1)
			{
				return CreateConvexHull(desc, 0, desc.pointCount);
			}
			// 複数ハル = 静的複合形状(子はエンティティローカルで既に配置済みの点群なので変換は恒等)。
			JPH::StaticCompoundShapeSettings compound;
			for (uint32_t h = 0; h < hullCount; ++h)
			{
				JPH::ShapeSettings::ShapeResult hull{
					CreateConvexHull(desc, desc.hullOffsets[h], desc.hullOffsets[h + 1]) };
				if (hull.HasError())
				{
					return hull;
				}
				compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), hull.Get());
			}
			return compound.Create();
		}

		/** トライメッシュを生成する。 */
		[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateTriangleMesh(const PhysicsShapeDesc& desc)
		{
			JPH::ShapeSettings::ShapeResult result;
			if (desc.points == nullptr || desc.indices == nullptr
				|| desc.indexCount < 3 || desc.indexCount % 3 != 0)
			{
				result.SetError("Mesh: 頂点/インデックスが不正(3 の倍数の三角形リスト必要)");
				return result;
			}
			JPH::VertexList vertices;
			vertices.reserve(desc.pointCount);
			for (uint32_t i = 0; i < desc.pointCount; ++i)
			{
				const Vector3f& p{ desc.points[i] };
				vertices.push_back(JPH::Float3{ p.GetX(), p.GetY(), p.GetZ() });
			}
			JPH::IndexedTriangleList triangles;
			triangles.reserve(desc.indexCount / 3);
			for (uint32_t i = 0; i + 2 < desc.indexCount; i += 3)
			{
				triangles.push_back(JPH::IndexedTriangle{
					desc.indices[i], desc.indices[i + 1], desc.indices[i + 2] });
			}
			JPH::MeshShapeSettings settings{ std::move(vertices), std::move(triangles) };
			return settings.Create();
		}

		/** ハイトフィールドを生成する(地形)。高さ配列は Jolt 側へコピーされる。 */
		[[nodiscard]] JPH::ShapeSettings::ShapeResult CreateHeightField(const PhysicsShapeDesc& desc)
		{
			JPH::ShapeSettings::ShapeResult result;
			const uint32_t n{ desc.heightSampleCount };
			if (desc.heightSamples == nullptr || n < 2 || ((n - 1) % 2) != 0)
			{
				result.SetError("HeightField: サンプル数が不正((n-1) は blockSize=2 の倍数必要)");
				return result;
			}
			static_assert(kHeightFieldNoCollision == JPH::HeightFieldShapeConstants::cNoCollisionValue,
				"kHeightFieldNoCollision は Jolt の cNoCollisionValue と一致させる");
			JPH::HeightFieldShapeSettings settings{ desc.heightSamples, ToJph(desc.heightOffset),
				ToJph(desc.heightScale), n };
			if (desc.heightMaterialIndices != nullptr)
			{
				const uint32_t quads{ (n - 1) * (n - 1) };
				settings.mMaterialIndices.assign(desc.heightMaterialIndices, desc.heightMaterialIndices + quads);
				uint8_t maxIndex{ 0 };
				for (uint32_t i = 0; i < quads; ++i) maxIndex = (std::max)(maxIndex, desc.heightMaterialIndices[i]);
				settings.mMaterials.resize(static_cast<size_t>(maxIndex) + 1, JPH::PhysicsMaterial::sDefault);
			}
			return settings.Create();
		}

		[[nodiscard]] bool IsIdentityScale(const Vector3f& scale)
		{
			const auto near1{ [](float v) { return std::abs(v - 1.0f) < 1.0e-4f; } };
			return near1(scale.GetX()) && near1(scale.GetY()) && near1(scale.GetZ());
		}

		/** スケール適用前の形状を生成する(失敗 = nullptr)。凸半径は最小半辺の半分まで自動で縮める(小箱対策)。 */
		[[nodiscard]] JPH::RefConst<JPH::Shape> CreateUnscaledShape(const PhysicsShapeDesc& desc)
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
			case PhysicsShapeType::ConvexHull:
				result = CreateConvexHullSet(desc);
				break;
			case PhysicsShapeType::Mesh:
				result = CreateTriangleMesh(desc);
				break;
			case PhysicsShapeType::HeightField:
				result = CreateHeightField(desc);
				break;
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

		/** ワールドスケールを ScaledShape で適用する(単位スケールはそのまま。共有 inner shape は不変)。 */
		[[nodiscard]] JPH::RefConst<JPH::Shape> ApplyScale(JPH::RefConst<JPH::Shape> shape, const Vector3f& scale)
		{
			if (shape == nullptr || IsIdentityScale(scale))
			{
				return shape;
			}
			// Jolt はゼロスケールをアサートでブレークする(エディタでスケールを 0 にした瞬間に落ちる)。
			// 0 近傍の軸は符号を保って最小値へ丸める(形は潰れたまま・プロセスは生きる)。
			constexpr float kMinScale{ 1.0e-4f };
			const auto safeAxis{ [](const float value) -> float {
				if (!(std::abs(value) >= kMinScale)) // NaN も丸める
				{
					return std::signbit(value) ? -kMinScale : kMinScale;
				}
				return value;
			} };
			const Vector3f safe{ safeAxis(scale.GetX()), safeAxis(scale.GetY()), safeAxis(scale.GetZ()) };
			return new JPH::ScaledShape{ shape, ToJph(safe) };
		}

		/** 形状を生成する(失敗 = nullptr)。ConvexHull/Mesh はワールドスケールを ScaledShape で適用。 */
		[[nodiscard]] JPH::RefConst<JPH::Shape> CreateScaledShape(const PhysicsShapeDesc& desc)
		{
			JPH::RefConst<JPH::Shape> shape{ CreateUnscaledShape(desc) };
			// プリミティブは寸法焼き込み済み(scale を二重適用しない)。
			if (desc.type == PhysicsShapeType::ConvexHull || desc.type == PhysicsShapeType::Mesh)
			{
				return ApplyScale(shape, desc.scale);
			}
			return shape;
		}

		[[nodiscard]] JPH::EMotionType ToJphMotion(PhysicsMotionType motion) noexcept
		{
			return motion == PhysicsMotionType::Static ? JPH::EMotionType::Static
				: motion == PhysicsMotionType::Kinematic ? JPH::EMotionType::Kinematic
				: JPH::EMotionType::Dynamic;
		}
	}

	//--- PhysicsCookedShape ----------------------------------------------------------------
	struct PhysicsCookedShape::Impl final
	{
		JPH::RefConst<JPH::Shape> shape{};
		PhysicsShapeType type{ PhysicsShapeType::Box };
	};

	PhysicsCookedShape::PhysicsCookedShape() = default;
	PhysicsCookedShape::~PhysicsCookedShape() = default;
	PhysicsCookedShape::PhysicsCookedShape(PhysicsCookedShape&&) noexcept = default;
	PhysicsCookedShape& PhysicsCookedShape::operator=(PhysicsCookedShape&&) noexcept = default;

	bool PhysicsCookedShape::IsValid() const noexcept
	{
		return _impl && _impl->shape != nullptr;
	}

	PhysicsShapeType PhysicsCookedShape::Type() const noexcept
	{
		return _impl ? _impl->type : PhysicsShapeType::Box;
	}

	PhysicsWorld::PhysicsWorld(const PhysicsWorldDesc& desc)
	{
		EnsureJoltInitialized();
		_impl = std::make_unique<Impl>();
		_impl->system.Init(desc.maxBodies, 0, desc.maxBodyPairs, desc.maxContactConstraints,
			_impl->broadPhaseLayers, _impl->objectVsBroadPhase, _impl->objectLayerPairs);
		_impl->system.SetContactListener(&_impl->contactListener); // Overlap 応答の対を sensor 接触にする
		_impl->system.SetGravity(ToJph(desc.gravity));
	}

	PhysicsWorld::~PhysicsWorld() = default;

	PhysicsCookedShape PhysicsWorld::CookShape(const PhysicsShapeDesc& desc)
	{
		// EnsureJoltInitialized はワールド生成時に済んでいる前提(形状構築は Factory/allocator を使う)。
		// ワーカーから呼ばれる: ワールドの状態には一切触れない(純関数)。
		EnsureJoltInitialized();
		PhysicsCookedShape cooked{};
		cooked._impl = std::make_unique<PhysicsCookedShape::Impl>();
		cooked._impl->type = desc.type;
		cooked._impl->shape = CreateUnscaledShape(desc);
		return cooked;
	}

	PhysicsShapeId PhysicsWorld::AdoptShape(PhysicsCookedShape&& cooked)
	{
		if (!cooked.IsValid())
		{
			return PhysicsShapeId{};
		}
		const uint32_t id{ _impl->nextShapeId++ };
		_impl->shapes.emplace(id, Impl::SharedShape{ std::move(cooked._impl->shape), cooked._impl->type });
		cooked._impl.reset();
		return PhysicsShapeId{ id };
	}

	PhysicsShapeId PhysicsWorld::CreateShape(const PhysicsShapeDesc& desc)
	{
		return AdoptShape(CookShape(desc));
	}

	void PhysicsWorld::DestroyShape(PhysicsShapeId shape)
	{
		if (shape.IsValid())
		{
			_impl->shapes.erase(shape.value); // ボディが持つ RefConst は生き続ける(Jolt の参照カウント)
		}
	}

	uint32_t PhysicsWorld::ShapeCount() const noexcept
	{
		return static_cast<uint32_t>(_impl->shapes.size());
	}

	namespace
	{
	/** 形状からボディを 1 個作る共通経路(レイヤ/Sensor/質量/Static 限定の判定はここ 1 箇所)。publish=false = 追加しない(準備)。 */
	[[nodiscard]] PhysicsBodyId AddBodyWithShape(JPH::PhysicsSystem& system, physics_impl::CollisionProfileTable& profiles,
		JPH::RefConst<JPH::Shape> shape, bool staticOnlyShape, const PhysicsBodyDesc& desc, const bool publish = true)
	{
		if (shape == nullptr)
		{
			return PhysicsBodyId{};
		}
		// トライメッシュ/ハイトフィールドは静的専用(Jolt の MustBeStatic 制約)。動かすものは凸包を使う。
		if (staticOnlyShape && desc.motionType != PhysicsMotionType::Static)
		{
			ZEN_LOG(LogPhysics, Warning,
				u8"Mesh/HeightField 形状は Static 専用です(Kinematic/Dynamic は ConvexHull を使用)。ボディを生成しません");
			return PhysicsBodyId{};
		}
		// Query(Sensor)は専用クラス = Static/他 Query と対を作らない(検出専用。Collision.md D12)。
		// 下位ビットは衝突プロファイルの slot(CollisionChannels.md)。
		const uint32_t layerClass{ desc.sensor ? ObjectLayers::Query
			: desc.motionType == PhysicsMotionType::Static ? ObjectLayers::NonMoving : ObjectLayers::Moving };
		const JPH::ObjectLayer layer{ MakeObjectLayer(layerClass, profiles.Intern(desc.profile)) };
		JPH::BodyCreationSettings settings{ shape, ToJph(desc.position), ToJphQuat(desc.rotation),
			ToJphMotion(desc.motionType), layer };
		settings.mFriction = desc.friction;
		settings.mRestitution = desc.restitution;
		settings.mIsSensor = desc.sensor;
		if (desc.massKg > 0.0f && desc.motionType == PhysicsMotionType::Dynamic)
		{
			settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
			settings.mMassPropertiesOverride.mMass = desc.massKg;
		}
		JPH::BodyInterface& bodies{ system.GetBodyInterface() };
		JPH::BodyID id{};
		if (publish)
		{
			id = bodies.CreateAndAddBody(settings, desc.activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
		}
		else if (const JPH::Body* body{ bodies.CreateBody(settings) })
		{
			id = body->GetID();
		}
		if (id.IsInvalid())
		{
			ZEN_LOG(LogPhysics, Error, u8"剛体の生成に失敗(maxBodies 超過の可能性)");
			return PhysicsBodyId{};
		}
		return ToId(id);
	}
	}

	PhysicsBodyId PhysicsWorld::CreateBody(PhysicsShapeId shapeId, const Vector3f& scale, const PhysicsBodyDesc& desc)
	{
		const auto it{ _impl->shapes.find(shapeId.value) };
		if (!shapeId.IsValid() || it == _impl->shapes.end())
		{
			return PhysicsBodyId{};
		}
		const Impl::SharedShape& shared{ it->second };
		// 共有 inner shape を ScaledShape で包む(単位スケールはそのまま共有)。プリミティブも同じ規則
		// (共有形状は寸法焼き込みをしない=スケールは常にここで掛かる)。
		return AddBodyWithShape(_impl->system, _impl->profiles, ApplyScale(shared.shape, scale),
			shared.type == PhysicsShapeType::Mesh || shared.type == PhysicsShapeType::HeightField, desc);
	}

	PhysicsBodyId PhysicsWorld::CreateBodyUnpublished(PhysicsShapeId shapeId, const Vector3f& scale, const PhysicsBodyDesc& desc)
	{
		const auto it{ _impl->shapes.find(shapeId.value) };
		if (!shapeId.IsValid() || it == _impl->shapes.end())
		{
			return PhysicsBodyId{};
		}
		const Impl::SharedShape& shared{ it->second };
		return AddBodyWithShape(_impl->system, _impl->profiles, ApplyScale(shared.shape, scale),
			shared.type == PhysicsShapeType::Mesh || shared.type == PhysicsShapeType::HeightField, desc, false);
	}

	void PhysicsWorld::PublishBodies(const Span<const PhysicsBodyId> bodies)
	{
		std::vector<JPH::BodyID> ids{};
		ids.reserve(bodies.size());
		for (const PhysicsBodyId body : bodies)
		{
			if (body.IsValid())
			{
				ids.push_back(FromId(body));
			}
		}
		if (ids.empty())
		{
			return;
		}
		JPH::BodyInterface& bodyInterface{ _impl->system.GetBodyInterface() };
		const int count{ static_cast<int>(ids.size()) };
		JPH::BodyInterface::AddState state{ bodyInterface.AddBodiesPrepare(ids.data(), count) };
		bodyInterface.AddBodiesFinalize(ids.data(), count, state, JPH::EActivation::DontActivate);
	}

	void PhysicsWorld::DestroyBodies(const Span<const PhysicsBodyId> bodies, const bool published)
	{
		std::vector<JPH::BodyID> ids{};
		ids.reserve(bodies.size());
		for (const PhysicsBodyId body : bodies)
		{
			if (body.IsValid())
			{
				ids.push_back(FromId(body));
			}
		}
		if (ids.empty())
		{
			return;
		}
		JPH::BodyInterface& bodyInterface{ _impl->system.GetBodyInterface() };
		const int count{ static_cast<int>(ids.size()) };
		if (published)
		{
			bodyInterface.RemoveBodies(ids.data(), count);
		}
		bodyInterface.DestroyBodies(ids.data(), count);
		for (const JPH::BodyID id : ids)
		{
			_impl->partCounts.erase(id.GetIndexAndSequenceNumber());
		}
	}

	PhysicsBodyId PhysicsWorld::CreateBody(Span<const PhysicsCompoundPart> parts, const PhysicsBodyDesc& desc)
	{
		std::vector<uint32_t> sources{};
		return CreateBody(parts, desc, sources);
	}

	PhysicsBodyId PhysicsWorld::CreateBody(Span<const PhysicsCompoundPart> parts, const PhysicsBodyDesc& desc,
		std::vector<uint32_t>& outPartSources)
	{
		outPartSources.clear();
		if (parts.empty())
		{
			return PhysicsBodyId{};
		}
		// 各部品の形状(共有形状はスケールを掛ける / primitive は都度構築=寸法焼き込み済み)。
		std::vector<JPH::RefConst<JPH::Shape>> shapes{};
		shapes.reserve(parts.size());
		std::vector<const PhysicsCompoundPart*> used{};
		used.reserve(parts.size());
		bool staticOnly{ false };
		for (const PhysicsCompoundPart& part : parts)
		{
			JPH::RefConst<JPH::Shape> shape{};
			if (part.shape.IsValid())
			{
				const auto it{ _impl->shapes.find(part.shape.value) };
				if (it == _impl->shapes.end())
				{
					continue; // 解放済み id = 部品を飛ばす(他の部品で成立させる)
				}
				shape = ApplyScale(it->second.shape, part.scale);
				staticOnly = staticOnly || it->second.type == PhysicsShapeType::Mesh
					|| it->second.type == PhysicsShapeType::HeightField;
			}
			else
			{
				shape = CreateUnscaledShape(part.primitive);
				staticOnly = staticOnly || part.primitive.type == PhysicsShapeType::Mesh
					|| part.primitive.type == PhysicsShapeType::HeightField;
			}
			if (shape == nullptr)
			{
				continue;
			}
			shapes.push_back(std::move(shape));
			used.push_back(&part);
		}
		if (shapes.empty())
		{
			return PhysicsBodyId{};
		}
		const auto isIdentityLocal{ [](const PhysicsCompoundPart& part) noexcept
		{
			return part.localPosition == Vector3f{ 0.0f, 0.0f, 0.0f }
				&& part.localRotation == Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f };
		} };
		// 部品番号 → 入力 parts の添字(抜けた部品があると番号がずれる。呼び手が Collider を引くための表)。
		for (const PhysicsCompoundPart* part : used)
		{
			outPartSources.push_back(static_cast<uint32_t>(part - parts.data()));
		}
		if (shapes.size() == 1 && isIdentityLocal(*used[0]))
		{
			return AddBodyWithShape(_impl->system, _impl->profiles, shapes[0], staticOnly, desc);
		}
		JPH::StaticCompoundShapeSettings compound{};
		for (size_t i{ 0 }; i < shapes.size(); ++i)
		{
			compound.AddShape(ToJph(used[i]->localPosition), ToJphQuat(used[i]->localRotation), shapes[i]);
		}
		const JPH::ShapeSettings::ShapeResult result{ compound.Create() };
		if (result.HasError())
		{
			ZEN_LOG(LogPhysics, Error, u8"複合形状の生成に失敗: {Error}",
				reinterpret_cast<const char8_t*>(result.GetError().c_str()));
			outPartSources.clear();
			return PhysicsBodyId{};
		}
		const PhysicsBodyId body{ AddBodyWithShape(_impl->system, _impl->profiles, result.Get(), staticOnly, desc) };
		if (body.IsValid())
		{
			_impl->partCounts[FromId(body).GetIndexAndSequenceNumber()] = static_cast<uint32_t>(shapes.size()); // 部品の複合(1 部品の複合形状と区別)
		}
		else
		{
			outPartSources.clear();
		}
		return body;
	}

	uint32_t PhysicsWorld::BodyPartCount(const PhysicsBodyId body) const
	{
		if (!body.IsValid())
		{
			return 0;
		}
		const auto it{ _impl->partCounts.find(FromId(body).GetIndexAndSequenceNumber()) };
		return it != _impl->partCounts.end() ? it->second : 1u;
	}

	bool PhysicsWorld::Impl::ResolveBodyPart(const JPH::BodyID id, const uint32_t partIndex, JPH::RefConst<JPH::Shape>& outShape,
		JPH::RMat44& outCenterOfMassTransform) const
	{
		const auto it{ partCounts.find(id.GetIndexAndSequenceNumber()) };
		const uint32_t partCount{ it != partCounts.end() ? it->second : 1u };
		if (partIndex >= partCount)
		{
			return false;
		}
		const JPH::BodyLockRead lock{ system.GetBodyLockInterface(), id };
		if (!lock.Succeeded())
		{
			return false;
		}
		const JPH::Body& body{ lock.GetBody() };
		if (partCount == 1)
		{
			outShape = body.GetShape();
			outCenterOfMassTransform = body.GetCenterOfMassTransform();
			return true;
		}
		if (body.GetShape()->GetSubType() != JPH::EShapeSubType::StaticCompound)
		{
			return false; // 部品の複合は常に StaticCompound(CreateBody(parts))。違えば表が壊れている
		}
		const auto* compound{ static_cast<const JPH::StaticCompoundShape*>(body.GetShape()) };
		const JPH::CompoundShape::SubShape& sub{ compound->GetSubShape(partIndex) };
		outShape = sub.mShape;
		// 部品の重心の変換 = ボディの重心の変換 × 部品の局所変換(複合の重心基準)。
		outCenterOfMassTransform = body.GetCenterOfMassTransform() * sub.GetLocalTransformNoScale(JPH::Vec3::sOne());
		return true;
	}

	uint32_t PhysicsWorld::Impl::PartIndexOf(const JPH::BodyID id, const JPH::SubShapeID subShapeId) const
	{
		const auto it{ partCounts.find(id.GetIndexAndSequenceNumber()) };
		if (it == partCounts.end() || it->second <= 1)
		{
			return 0;
		}
		const JPH::BodyLockRead lock{ system.GetBodyLockInterface(), id };
		if (!lock.Succeeded() || lock.GetBody().GetShape()->GetSubType() != JPH::EShapeSubType::StaticCompound)
		{
			return 0;
		}
		const auto* compound{ static_cast<const JPH::StaticCompoundShape*>(lock.GetBody().GetShape()) };
		JPH::SubShapeID remainder{};
		const uint32_t index{ compound->GetSubShapeIndexFromID(subShapeId, remainder) };
		return index < it->second ? index : 0;
	}

	namespace
	{
		/** 自分のボディを除くフィルタ(重なりの問い合わせ)。 */
		class ExcludeBodyFilter final : public JPH::BodyFilter
		{
		public:
			explicit ExcludeBodyFilter(const JPH::BodyID id) noexcept : _id{ id } {}
			bool ShouldCollide(const JPH::BodyID& id) const override { return id != _id; }

		private:
			JPH::BodyID _id;
		};
	}

	uint32_t PhysicsWorld::CollideBodyPart(const PhysicsBodyId body, const uint32_t partIndex, std::vector<PhysicsOverlapHit>& out) const
	{
		if (!body.IsValid())
		{
			return 0;
		}
		const JPH::BodyID id{ FromId(body) };
		JPH::RefConst<JPH::Shape> shape{};
		JPH::RMat44 transform{};
		if (!_impl->ResolveBodyPart(id, partIndex, shape, transform))
		{
			return 0;
		}
		JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector{};
		const JPH::CollideShapeSettings settings{};
		const ExcludeBodyFilter selfFilter{ id };
		_impl->system.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), transform, settings, JPH::RVec3::sZero(),
			collector, {}, {}, selfFilter);
		const size_t first{ out.size() };
		for (const JPH::CollideShapeResult& hit : collector.mHits)
		{
			const PhysicsOverlapHit result{ ToId(hit.mBodyID2), _impl->PartIndexOf(hit.mBodyID2, hit.mSubShapeID2) };
			// 同じ (ボディ, 部品) は 1 件に(面ごと・部品ごとに複数のヒットが来る)。
			if (std::find(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), result) == out.end())
			{
				out.push_back(result);
			}
		}
		return static_cast<uint32_t>(out.size() - first);
	}

	PhysicsBodyId PhysicsWorld::CreateBody(const PhysicsBodyDesc& desc)
	{
		// トライメッシュは静的専用(Jolt の MustBeStatic 制約)。動かすものは凸包を使う。
		if ((desc.shape.type == PhysicsShapeType::Mesh || desc.shape.type == PhysicsShapeType::HeightField)
			&& desc.motionType != PhysicsMotionType::Static)
		{
			ZEN_LOG(LogPhysics, Warning,
				u8"Mesh/HeightField 形状は Static 専用です(Kinematic/Dynamic は ConvexHull を使用)。ボディを生成しません");
			return PhysicsBodyId{};
		}
		return AddBodyWithShape(_impl->system, _impl->profiles, CreateScaledShape(desc.shape),
			desc.shape.type == PhysicsShapeType::Mesh || desc.shape.type == PhysicsShapeType::HeightField, desc);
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
		_impl->partCounts.erase(id.GetIndexAndSequenceNumber());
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

	bool PhysicsWorld::SetBodyFriction(PhysicsBodyId body, const float friction)
	{
		if (!body.IsValid())
		{
			return false;
		}
		JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ FromId(body) };
		if (!bodies.IsAdded(id))
		{
			return false;
		}
		bodies.SetFriction(id, friction);
		// スリープ中だと新しい値で動き出せない(摩擦 0 にした箱が斜面で寝たまま)ので起こす。
		if (bodies.GetMotionType(id) != JPH::EMotionType::Static)
		{
			bodies.ActivateBody(id);
		}
		return true;
	}

	bool PhysicsWorld::SetBodyRestitution(PhysicsBodyId body, const float restitution)
	{
		if (!body.IsValid())
		{
			return false;
		}
		JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ FromId(body) };
		if (!bodies.IsAdded(id))
		{
			return false;
		}
		bodies.SetRestitution(id, restitution);
		if (bodies.GetMotionType(id) != JPH::EMotionType::Static)
		{
			bodies.ActivateBody(id);
		}
		return true;
	}

	bool PhysicsWorld::SetBodyMass(PhysicsBodyId body, const float massKg)
	{
		if (!body.IsValid())
		{
			return false;
		}
		JPH::BodyLockWrite lock{ _impl->system.GetBodyLockInterface(), FromId(body) };
		if (!lock.Succeeded())
		{
			return false;
		}
		JPH::Body& joltBody{ lock.GetBody() };
		if (joltBody.GetMotionType() != JPH::EMotionType::Dynamic)
		{
			return false; // Static / Kinematic は運動特性を持たない(質量の意味が無い)
		}
		JPH::MotionProperties* motion{ joltBody.GetMotionProperties() };
		// CreateBody と同じ規則: 0 以下は形状の体積 × 既定密度、正なら慣性を同じ比で質量へ合わせる。
		JPH::MassProperties massProperties{ joltBody.GetShape()->GetMassProperties() };
		if (massKg > 0.0f)
		{
			massProperties.ScaleToMass(massKg);
		}
		motion->SetMassProperties(motion->GetAllowedDOFs(), massProperties);
		lock.ReleaseLock();
		_impl->system.GetBodyInterface().ActivateBody(FromId(body)); // 質量が変わった = 釣り合いが変わる(寝たままにしない)
		return true;
	}

	bool PhysicsWorld::GetBodyVelocity(PhysicsBodyId body, Vector3f& outLinear, Vector3f& outAngular) const
	{
		if (!body.IsValid())
		{
			return false;
		}
		const JPH::BodyLockRead lock{ _impl->system.GetBodyLockInterface(), FromId(body) };
		if (!lock.Succeeded() || lock.GetBody().IsStatic())
		{
			return false;
		}
		outLinear = FromJph(lock.GetBody().GetLinearVelocity());
		outAngular = FromJph(lock.GetBody().GetAngularVelocity());
		return true;
	}

	bool PhysicsWorld::SetBodyVelocity(PhysicsBodyId body, const Vector3f& linear, const Vector3f& angular)
	{
		if (!body.IsValid())
		{
			return false;
		}
		JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ FromId(body) };
		if (!bodies.IsAdded(id) || bodies.GetMotionType(id) == JPH::EMotionType::Static)
		{
			return false;
		}
		bodies.SetLinearAndAngularVelocity(id, ToJph(linear), ToJph(angular)); // 速度が非 0 なら起こす(Jolt の規則)
		return true;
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
		return CastRay(origin, direction, maxDistance, PhysicsQueryChannelFilter{}, outHit);
	}

	namespace
	{
		/** チャネルフィルタをボディ単位で当てる(ObjectLayer の slot → プロファイル)。 */
		class ChannelBodyFilter final : public JPH::BodyFilter
		{
		public:
			ChannelBodyFilter(const physics_impl::CollisionProfileTable& profiles, const PhysicsQueryChannelFilter& filter) noexcept
				: _profiles{ &profiles }, _filter{ filter } {}
			bool ShouldCollideLocked(const JPH::Body& body) const override
			{
				return PhysicsProfileAcceptsQuery(_profiles->OfLayer(body.GetObjectLayer()), _filter);
			}

		private:
			const physics_impl::CollisionProfileTable* _profiles;
			PhysicsQueryChannelFilter _filter;
		};
	}

	bool PhysicsWorld::CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
		const PhysicsQueryChannelFilter& filter, PhysicsRayHit& outHit) const
	{
		const JPH::RRayCast ray{ ToJph(origin), ToJph(direction) * maxDistance };
		JPH::RayCastResult hit;
		const ChannelBodyFilter bodyFilter{ _impl->profiles, filter };
		if (!_impl->system.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, bodyFilter))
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
			outHit.objectChannel = _impl->profiles.OfLayer(lock.GetBody().GetObjectLayer()).objectChannel;
		}
		return true;
	}

	namespace
	{
		/** チャネルフィルタ + ボディの述語(PhysicsQueryDesc)。述語は広域の候補段階(ShouldCollide)で、チャネルはロック後に見る。 */
		class QueryBodyFilter final : public JPH::BodyFilter
		{
		public:
			QueryBodyFilter(const physics_impl::CollisionProfileTable& profiles, const PhysicsQueryDesc& query) noexcept
				: _profiles{ &profiles }, _query{ &query } {}
			bool ShouldCollide(const JPH::BodyID& id) const override
			{
				return _query->bodies == nullptr || _query->bodies->Accept(ToId(id));
			}
			bool ShouldCollideLocked(const JPH::Body& body) const override
			{
				return PhysicsProfileAcceptsQuery(_profiles->OfLayer(body.GetObjectLayer()), _query->channels);
			}

		private:
			const physics_impl::CollisionProfileTable* _profiles;
			const PhysicsQueryDesc* _query;
		};

		/** スイープの結果を PhysicsRayHit へ(球 / 箱で共通)。 */
		void WriteShapeCastHit(const JPH::PhysicsSystem& system, const physics_impl::CollisionProfileTable& profiles,
			const JPH::ShapeCastResult& hit, PhysicsRayHit& outHit)
		{
			outHit.body = ToId(hit.mBodyID2);
			outHit.fraction = hit.mFraction;
			outHit.position = FromJph(hit.mContactPointOn2);
			// mPenetrationAxis = 相手を押し出す向き(自分→相手)。面法線は逆向き。
			const JPH::Vec3 axis{ hit.mPenetrationAxis };
			outHit.normal = axis.LengthSq() > 1.0e-12f ? FromJph(-axis.Normalized()) : Vector3f{ 0.0f, 1.0f, 0.0f };
			const JPH::BodyLockRead lock{ system.GetBodyLockInterface(), hit.mBodyID2 };
			if (lock.Succeeded())
			{
				outHit.objectChannel = profiles.OfLayer(lock.GetBody().GetObjectLayer()).objectChannel;
			}
		}
	}

	bool PhysicsWorld::CastRay(const Vector3f& origin, const Vector3f& direction, const float maxDistance,
		const PhysicsQueryDesc& query, PhysicsRayHit& outHit) const
	{
		if (maxDistance <= 0.0f)
		{
			return false;
		}
		const JPH::RRayCast ray{ ToJph(origin), ToJph(direction) * maxDistance };
		JPH::RayCastSettings settings{};
		if (query.surfaces)
		{
			// 面としてのレイ: 三角形 / 凸とも裏面を無視し、凸を solid として扱わない(開始点が中でも fraction 0 で捕まらない)。
			settings.SetBackFaceMode(JPH::EBackFaceMode::IgnoreBackFaces);
			settings.mTreatConvexAsSolid = false;
		}
		JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector{};
		const QueryBodyFilter bodyFilter{ _impl->profiles, query };
		_impl->system.GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, {}, bodyFilter);
		if (!collector.HadHit())
		{
			return false;
		}
		const JPH::RayCastResult& hit{ collector.mHit };
		outHit.body = ToId(hit.mBodyID);
		outHit.fraction = hit.mFraction;
		const JPH::RVec3 hitPosition{ ray.GetPointOnRay(hit.mFraction) };
		outHit.position = FromJph(hitPosition);
		const JPH::BodyLockRead lock{ _impl->system.GetBodyLockInterface(), hit.mBodyID };
		if (lock.Succeeded())
		{
			outHit.normal = FromJph(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPosition));
			outHit.objectChannel = _impl->profiles.OfLayer(lock.GetBody().GetObjectLayer()).objectChannel;
		}
		return true;
	}

	bool PhysicsWorld::CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
		const Vector3f& direction, const float maxDistance, const PhysicsQueryDesc& query, PhysicsRayHit& outHit) const
	{
		const float minHalf{ (std::min)({ halfExtents.GetX(), halfExtents.GetY(), halfExtents.GetZ() }) };
		if (minHalf <= 0.0f || maxDistance <= 0.0f)
		{
			return false;
		}
		// 凸半径は半辺より小さいこと(BoxShape の前提)。薄い箱でも作れるよう半辺の半分まで。
		const float convexRadius{ (std::min)(JPH::cDefaultConvexRadius, minHalf * 0.5f) };
		const JPH::BoxShape box{ ToJph(halfExtents), convexRadius };
		const JPH::Vec3 jDirection{ ToJph(direction) * maxDistance };
		const JPH::RShapeCast cast{ JPH::RShapeCast::sFromWorldTransform(
			&box, JPH::Vec3::sOne(), JPH::RMat44::sRotationTranslation(ToJphQuat(rotation), ToJph(position)), jDirection) };
		JPH::ShapeCastSettings settings{};
		settings.mReturnDeepestPoint = false;
		JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector{};
		const QueryBodyFilter bodyFilter{ _impl->profiles, query };
		_impl->system.GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(), collector, {}, {}, bodyFilter);
		if (!collector.HadHit())
		{
			return false;
		}
		WriteShapeCastHit(_impl->system, _impl->profiles, collector.mHit, outHit);
		return true;
	}

	bool PhysicsWorld::CastSphere(const Vector3f& origin, const float radius, const Vector3f& direction, const float maxDistance,
		const PhysicsQueryChannelFilter& filter, PhysicsRayHit& outHit) const
	{
		if (radius <= 0.0f || maxDistance <= 0.0f)
		{
			return false;
		}
		const JPH::SphereShape sphere{ radius };
		const JPH::Vec3 jDirection{ ToJph(direction) * maxDistance };
		const JPH::RShapeCast cast{ JPH::RShapeCast::sFromWorldTransform(
			&sphere, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(ToJph(origin)), jDirection) };
		JPH::ShapeCastSettings settings{};
		settings.mReturnDeepestPoint = false;
		JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector{};
		const ChannelBodyFilter bodyFilter{ _impl->profiles, filter };
		_impl->system.GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(), collector, {}, {}, bodyFilter);
		if (!collector.HadHit())
		{
			return false;
		}
		const JPH::ShapeCastResult& hit{ collector.mHit };
		outHit.body = ToId(hit.mBodyID2);
		outHit.fraction = hit.mFraction;
		outHit.position = FromJph(hit.mContactPointOn2);
		// mPenetrationAxis = 相手を押し出す向き(自分→相手)。面法線は逆向き。
		const JPH::Vec3 axis{ hit.mPenetrationAxis };
		outHit.normal = axis.LengthSq() > 1.0e-12f ? FromJph(-axis.Normalized()) : Vector3f{ 0.0f, 1.0f, 0.0f };
		const JPH::BodyLockRead lock{ _impl->system.GetBodyLockInterface(), hit.mBodyID2 };
		if (lock.Succeeded())
		{
			outHit.objectChannel = _impl->profiles.OfLayer(lock.GetBody().GetObjectLayer()).objectChannel;
		}
		return true;
	}

	bool PhysicsWorld::SetBodyCollisionProfile(PhysicsBodyId body, const PhysicsCollisionProfile& profile)
	{
		if (!body.IsValid())
		{
			return false;
		}
		JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ FromId(body) };
		if (!bodies.IsAdded(id))
		{
			return false;
		}
		const uint32_t layerClass{ LayerClassOf(bodies.GetObjectLayer(id)) };
		bodies.SetObjectLayer(id, MakeObjectLayer(layerClass, _impl->profiles.Intern(profile)));
		// スリープ中だと対の再評価が起きない(床を無視する設定へ変えても寝たまま浮く)ので起こす。
		if (bodies.GetMotionType(id) != JPH::EMotionType::Static)
		{
			bodies.ActivateBody(id);
		}
		return true;
	}

	bool PhysicsWorld::GetBodyCollisionProfile(PhysicsBodyId body, PhysicsCollisionProfile& outProfile) const
	{
		if (!body.IsValid())
		{
			return false;
		}
		const JPH::BodyInterface& bodies{ _impl->system.GetBodyInterface() };
		const JPH::BodyID id{ FromId(body) };
		if (!bodies.IsAdded(id))
		{
			return false;
		}
		outProfile = _impl->profiles.OfLayer(bodies.GetObjectLayer(id));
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
