#include <ZnNavigationIntegration/WorldNavigation.h>

#include <ZnNavigationIntegration/NavigationComponents.h>
#include <ZnNavigation/NavGeometry.h>
#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Tasks/TaskSystem.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <type_traits>
#include <fstream>
#include <unordered_set>
#include <vector>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldNavigation)
	ZEN_END_REFLECT(WorldNavigation)

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogNavigation, Info, All);

	namespace
	{
		// 登録中の WorldNavigation(コンソールコマンドが全 World を辿る。ゲームスレッド専用)。
		std::vector<WorldNavigation*>& Instances()
		{
			static std::vector<WorldNavigation*> instances{};
			return instances;
		}

		CVarInt GCVarNavDraw(u8"nav.draw", 0, u8"ナビメッシュの辺を描く(1 = 描く。境界 = 橙・内部 = 緑)");

		ConsoleCommand GCmdNavBuild{ u8"nav.build", u8"全 World のナビメッシュを衝突形状から作り直す(Docs/Design/Navigation.md)",
			[](Span<const StringView>)
			{
				WorldNavigation::ForEachInstance([](WorldNavigation& navigation) { (void)navigation.Rebuild(); });
			} };

		/** 最後に登録された World(遊んでいる World)のナビ。無ければ null。 */
		[[nodiscard]] WorldNavigation* LatestInstance()
		{
			return Instances().empty() ? nullptr : Instances().back();
		}

		ConsoleCommand GCmdNavSave{ u8"nav.save", u8"遊んでいる World のナビメッシュ(全種類)をファイルへ書く: nav.save <path>",
			[](Span<const StringView> args)
			{
				WorldNavigation* navigation{ LatestInstance() };
				if (navigation != nullptr && !args.empty())
				{
					(void)navigation->SaveToFile(args[0]);
				}
			} };

		ConsoleCommand GCmdNavLoad{ u8"nav.load", u8"遊んでいる World へナビメッシュをファイルから読む: nav.load <path>",
			[](Span<const StringView> args)
			{
				WorldNavigation* navigation{ LatestInstance() };
				if (navigation != nullptr && !args.empty())
				{
					(void)navigation->LoadFromFile(args[0]);
				}
			} };

		[[nodiscard]] Vector3f TransformPoint(const WorldTransform& transform, const Vector3f& local)
		{
			const Vector3f scaled{ local.GetX() * transform.scale.GetX(), local.GetY() * transform.scale.GetY(),
				local.GetZ() * transform.scale.GetZ() };
			return transform.translation + transform.rotation.RotateVector(scaled);
		}

		/** 軸平行の箱(ローカル)を、エンティティの変換を掛けた 8 点の箱としてワールドへ足す。 */
		void AddTransformedBox(nav::NavGeometry& geometry, const WorldTransform& transform, const Vector3f& halfExtents)
		{
			Vector3f corners[8];
			for (uint32_t i{ 0 }; i < 8; ++i)
			{
				const Vector3f local{ (i & 1u) != 0u ? halfExtents.GetX() : -halfExtents.GetX(), (i & 2u) != 0u ? halfExtents.GetY() : -halfExtents.GetY(),
					(i & 4u) != 0u ? halfExtents.GetZ() : -halfExtents.GetZ() };
				corners[i] = TransformPoint(transform, local);
			}
			// 角の番号 = x(bit0) / y(bit1) / z(bit2)。外向き(上面は上から見て反時計回り)。
			constexpr uint32_t kTriangles[36]{
				2, 6, 7, 2, 7, 3, // +Y
				0, 1, 5, 0, 5, 4, // −Y
				0, 2, 3, 0, 3, 1, // −Z
				4, 5, 7, 4, 7, 6, // +Z
				0, 4, 6, 0, 6, 2, // −X
				1, 3, 7, 1, 7, 5, // +X
			};
			geometry.AddTriangles(Span<const Vector3f>{ corners, 8 }, Span<const uint32_t>{ kTriangles, 36 });
		}

		/** 障害物の箱(ワールドの軸平行。回転した箱は外接する箱で近似)。 */
		[[nodiscard]] nav::NavBounds ObstacleBoxOf(const WorldTransform& transform, const NavObstacleComponent& obstacle)
		{
			const Vector3f e{ std::fabs(obstacle.HalfExtents().GetX() * transform.scale.GetX()),
				std::fabs(obstacle.HalfExtents().GetY() * transform.scale.GetY()),
				std::fabs(obstacle.HalfExtents().GetZ() * transform.scale.GetZ()) };
			const Vector3f ax{ transform.rotation.RotateVector(Vector3f{ e.GetX(), 0.0f, 0.0f }) };
			const Vector3f ay{ transform.rotation.RotateVector(Vector3f{ 0.0f, e.GetY(), 0.0f }) };
			const Vector3f az{ transform.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, e.GetZ() }) };
			const Vector3f half{ std::fabs(ax.GetX()) + std::fabs(ay.GetX()) + std::fabs(az.GetX()),
				std::fabs(ax.GetY()) + std::fabs(ay.GetY()) + std::fabs(az.GetY()),
				std::fabs(ax.GetZ()) + std::fabs(ay.GetZ()) + std::fabs(az.GetZ()) };
			return nav::NavBounds{ transform.translation - half, transform.translation + half };
		}

		[[nodiscard]] bool SameBox(const nav::NavBounds& a, const nav::NavBounds& b)
		{
			constexpr float kTolerance{ 0.05f }; // これ未満の移動では作り直さない
			return (a.min - b.min).Length() < kTolerance && (a.max - b.max).Length() < kTolerance;
		}

		[[nodiscard]] nav::NavBounds Union(const nav::NavBounds& a, const nav::NavBounds& b)
		{
			return nav::NavBounds{
				Vector3f{ (std::min)(a.min.GetX(), b.min.GetX()), (std::min)(a.min.GetY(), b.min.GetY()), (std::min)(a.min.GetZ(), b.min.GetZ()) },
				Vector3f{ (std::max)(a.max.GetX(), b.max.GetX()), (std::max)(a.max.GetY(), b.max.GetY()), (std::max)(a.max.GetZ(), b.max.GetZ()) } };
		}

		/** MeshCollider の形状ソース(自身の _shapeSource → 無ければ同エンティティの StaticMesh)。 */
		[[nodiscard]] const TResourcePtr<ResStaticMesh>* ResolveMeshSource(Entity& entity, const MeshColliderComponent& collider)
		{
			if (collider.ShapeSource().GetResourceId().IsValid())
			{
				return &collider.ShapeSource();
			}
			if (const StaticMeshComponent* mesh{ entity.FindComponentByType<StaticMeshComponent>() };
				mesh != nullptr && mesh->Mesh().GetResourceId().IsValid())
			{
				return &mesh->Mesh();
			}
			return nullptr;
		}

		void AddMeshCollider(nav::NavGeometry& geometry, const WorldTransform& transform, const ResStaticMesh& mesh,
			const MeshColliderComponent& collider, NavGeometryStats& stats)
		{
			const PhysicsBulkLease lease{ mesh.AcquirePhysicsBulkLease() };
			const MeshCollisionQuery data{ mesh.CollisionData(collider.Request()) };
			if (data.state == CollisionDataState::NotLoaded)
			{
				++stats.skippedNotLoaded;
				return;
			}
			if (!data.IsReady())
			{
				return; // 方針 None / 形状データ無し(物理と同じく当てない)
			}
			std::vector<Vector3f> vertices{};
			std::vector<uint32_t> indices{};
			if (data.kind == CollisionShapeKind::Complex)
			{
				vertices.reserve(data.complexPositions.size());
				for (const CollisionHullPoint& point : data.complexPositions)
				{
					vertices.push_back(TransformPoint(transform, Vector3f{ point.x, point.y, point.z }));
				}
				indices.assign(data.complexIndices.begin(), data.complexIndices.end());
			}
			else
			{
				// 凸包: 各ハルの三角形(ハルローカルの index)を、頂点の通し番号へずらして足す。
				for (const CollisionHullRange& hull : data.hulls)
				{
					const uint32_t base{ static_cast<uint32_t>(vertices.size()) };
					for (uint32_t i{ 0 }; i < hull.pointCount; ++i)
					{
						const CollisionHullPoint& point{ data.points[hull.pointOffset + i] };
						vertices.push_back(TransformPoint(transform, Vector3f{ point.x, point.y, point.z }));
					}
					for (uint32_t i{ 0 }; i < hull.indexCount; ++i)
					{
						indices.push_back(base + data.hullIndices[hull.indexOffset + i]);
					}
				}
			}
			if (!indices.empty())
			{
				geometry.AddTriangles(Span<const Vector3f>{ vertices.data(), vertices.size() }, Span<const uint32_t>{ indices.data(), indices.size() });
				++stats.meshColliders;
			}
		}

		void AddTerrain(nav::NavGeometry& geometry, const WorldTransform& transform, const ResTerrain& terrain, NavGeometryStats& stats)
		{
			const TerrainProduct* product{ terrain.Product() };
			const Span<const float> heights{ terrain.PhysicsHeights() };
			if (product == nullptr || heights.empty())
			{
				++stats.skippedNotLoaded;
				return;
			}
			// 物理と同じ並び(LOD0 のノードの順 = 物理高さのセクタ順。WorldPhysicsAttachment::CookTerrainSectorShapes)。
			// 地形の回転・拡縮は物理と同じく掛けない(平行移動だけ)。
			constexpr uint32_t n{ kTerrainSamplesPerNode };
			constexpr size_t kSamples{ static_cast<size_t>(n) * n };
			const float sectorSize{ product->sampleSpacing * static_cast<float>(kTerrainQuadsPerNode) };
			size_t sector{ 0 };
			for (const TerrainNodeRecord& record : terrain.Nodes())
			{
				if (record.lod != 0)
				{
					continue;
				}
				if ((sector + 1) * kSamples > heights.size())
				{
					break;
				}
				const Vector3f origin{ transform.translation + Vector3f{ product->originX + static_cast<float>(record.gridX) * sectorSize,
					product->originY, product->originZ + static_cast<float>(record.gridZ) * sectorSize } };
				// 穴 = 物理高さ FLT_MAX(kHeightFieldNoCollision)。
				geometry.AddHeightGrid(origin, product->sampleSpacing, n, n, heights.subspan(sector * kSamples, kSamples),
					nav::kNavAreaWalkable, 3.0e38f);
				++stats.terrainSectors;
				++sector;
			}
		}

		/**
		* 型 T(とその派生)を持つコンポーネントの所有 Entity を、索引の順(追加順)で outEntities の末尾へ足す。
		* 同じ Entity は最初に現れた位置に 1 回だけ(seen で畳む)。Range はこの関数の中で使い切る。
		*/
		template<typename T>
		void AppendOwners(World& world, std::vector<Entity*>& outEntities, std::unordered_set<uint64_t>& seen)
		{
			for (T* component : world.ComponentsOf<T>())
			{
				Entity* owner{ world.GetEntity(component->GetOwner()) };
				if (owner != nullptr && seen.insert(static_cast<uint64_t>(owner->GetId())).second)
				{
					outEntities.push_back(owner);
				}
			}
		}
	}

	void CollectWorldNavGeometry(World& world, nav::NavGeometry& outGeometry, TArray<nav::NavBounds>& outBounds, NavGeometryStats& outStats)
	{
		outStats = NavGeometryStats{};
		outBounds.Reset();
		// 候補 Entity = ナビに関わるコンポーネント(範囲・リンク・障害物・Modifier・地形・ColliderComponent 派生)の所有者。
		// World の型索引(Docs/Design/WorldTypeIndex.md §6)で集めるので Entity 数には依存しない。同じ Entity は最初に現れた
		// 位置に 1 回だけ置き、並びは型の順 × 各型の追加順で決定的(全 Entity 走査だった頃の slot 順とは違うが、Recast へ渡す
		// 形の集合は同じ)。Entity ごとの処理は従来どおり(範囲・リンク・障害物・地形は その Entity の最初の個体、Collider は全個体)。
		// NavModifier だけの Entity(形を持たない)も候補に入れる = IgnoreFromBuild の個数(skippedByModifier)が全走査の頃と同じ
		// 意味(Modifier で外した Entity の数)のまま(形が無いので出力には何も積まない)。
		std::vector<Entity*> candidates{};
		std::unordered_set<uint64_t> seen{};
		AppendOwners<NavMeshBoundsComponent>(world, candidates, seen);
		AppendOwners<NavLinkComponent>(world, candidates, seen);
		AppendOwners<NavObstacleComponent>(world, candidates, seen);
		AppendOwners<NavModifierComponent>(world, candidates, seen);
		AppendOwners<TerrainComponent>(world, candidates, seen);
		AppendOwners<ColliderComponent>(world, candidates, seen);
		for (Entity* candidate : candidates)
		{
			Entity& entity{ *candidate };
			if (const NavMeshBoundsComponent* boundsComponent{ entity.FindComponentByType<NavMeshBoundsComponent>() })
			{
				// 範囲は軸平行(回転は掛けない)。半径 = halfExtents × |拡縮|。
				const WorldTransform boundsTransform{ ComputeWorldTransform(world, entity.GetId()) };
				const Vector3f half{ std::fabs(boundsComponent->HalfExtents().GetX() * boundsTransform.scale.GetX()),
					std::fabs(boundsComponent->HalfExtents().GetY() * boundsTransform.scale.GetY()),
					std::fabs(boundsComponent->HalfExtents().GetZ() * boundsTransform.scale.GetZ()) };
				outBounds.Add(nav::NavBounds{ boundsTransform.translation - half, boundsTransform.translation + half });
				++outStats.boundsVolumes;
			}
			if (const NavLinkComponent* link{ entity.FindComponentByType<NavLinkComponent>() })
			{
				const WorldTransform linkTransform{ ComputeWorldTransform(world, entity.GetId()) };
				nav::NavOffMeshLink offMesh{};
				offMesh.start = TransformPoint(linkTransform, link->StartOffset());
				offMesh.end = TransformPoint(linkTransform, link->EndOffset());
				offMesh.radius = link->Radius();
				offMesh.bidirectional = link->Bidirectional();
				outGeometry.AddOffMeshLink(offMesh);
				++outStats.links;
			}
			if (const NavObstacleComponent* obstacle{ entity.FindComponentByType<NavObstacleComponent>() })
			{
				const nav::NavBounds box{ ObstacleBoxOf(ComputeWorldTransform(world, entity.GetId()), *obstacle) };
				outGeometry.AddObstacleBox(box.min, box.max);
				++outStats.obstacles;
			}
			const NavModifierComponent* modifier{ entity.FindComponentByType<NavModifierComponent>() };
			if (modifier != nullptr && modifier->IgnoreFromBuild())
			{
				++outStats.skippedByModifier;
				continue;
			}
			// エリアで塗るなら、このエンティティが足した頂点の範囲を後で箱にする。
			const size_t vertexStart{ outGeometry.GetVertexComponents().size() };
			const RigidBodyComponent* body{ entity.FindComponentByType<RigidBodyComponent>() };
			const bool isStatic{ body == nullptr || body->GetMotionType() == PhysicsBodyMotion::Static };
			const WorldTransform transform{ ComputeWorldTransform(world, entity.GetId()) };

			if (const TerrainComponent* terrainComponent{ entity.FindComponentByType<TerrainComponent>() })
			{
				if (const ResTerrain* terrain{ terrainComponent->Terrain().Get() })
				{
					AddTerrain(outGeometry, transform, *terrain, outStats);
				}
				else
				{
					++outStats.skippedNotLoaded;
				}
			}

			entity.ForEachComponent([&](const EntityComponent& component)
			{
				const ColliderComponent* collider{ Cast<const ColliderComponent>(&component) };
				if (collider == nullptr)
				{
					return;
				}
				if (!isStatic)
				{
					++outStats.skippedDynamic;
					return;
				}
				if (collider->IsQueryOnly())
				{
					++outStats.skippedQueryOnly;
					return;
				}
				const Vector3f absScale{ std::fabs(transform.scale.GetX()), std::fabs(transform.scale.GetY()), std::fabs(transform.scale.GetZ()) };
				WorldTransform unscaled{ transform };
				unscaled.scale = Vector3f{ 1.0f };
				if (const BoxColliderComponent* box{ Cast<const BoxColliderComponent>(collider) })
				{
					AddTransformedBox(outGeometry, transform, box->GetHalfExtents());
					++outStats.primitiveColliders;
				}
				else if (const SphereColliderComponent* sphere{ Cast<const SphereColliderComponent>(collider) })
				{
					const float radius{ sphere->GetRadius() * (std::max)({ absScale.GetX(), absScale.GetY(), absScale.GetZ() }) };
					AddTransformedBox(outGeometry, unscaled, Vector3f{ radius });
					++outStats.primitiveColliders;
				}
				else if (const CapsuleColliderComponent* capsule{ Cast<const CapsuleColliderComponent>(collider) })
				{
					const float radius{ capsule->GetRadius() * (std::max)(absScale.GetX(), absScale.GetZ()) };
					const float halfHeight{ capsule->GetHalfHeight() * absScale.GetY() };
					AddTransformedBox(outGeometry, unscaled, Vector3f{ radius, halfHeight + radius, radius });
					++outStats.primitiveColliders;
				}
				else if (const MeshColliderComponent* meshCollider{ Cast<const MeshColliderComponent>(collider) })
				{
					const TResourcePtr<ResStaticMesh>* source{ ResolveMeshSource(entity, *meshCollider) };
					const ResStaticMesh* mesh{ source != nullptr ? source->Get() : nullptr };
					if (mesh == nullptr)
					{
						if (source != nullptr)
						{
							++outStats.skippedNotLoaded;
						}
						return;
					}
					AddMeshCollider(outGeometry, transform, *mesh, *meshCollider, outStats);
				}
			});

			// エリア: 足した形の範囲(上へ 0.5 m の余裕 = 上面の歩ける面を含む)をエリアの箱で塗る。
			const Span<const float> vertices{ outGeometry.GetVertexComponents() };
			if (modifier != nullptr && modifier->Area() != 0 && modifier->Area() < nav::kNavAreaWalkable && vertices.size() > vertexStart)
			{
				Vector3f minimum{ 3.0e38f };
				Vector3f maximum{ -3.0e38f };
				for (size_t v{ vertexStart }; v + 2 < vertices.size(); v += 3)
				{
					minimum = Vector3f{ (std::min)(minimum.GetX(), vertices[v]), (std::min)(minimum.GetY(), vertices[v + 1]), (std::min)(minimum.GetZ(), vertices[v + 2]) };
					maximum = Vector3f{ (std::max)(maximum.GetX(), vertices[v]), (std::max)(maximum.GetY(), vertices[v + 1]), (std::max)(maximum.GetZ(), vertices[v + 2]) };
				}
				outGeometry.AddAreaBox(minimum - Vector3f{ 0.01f }, maximum + Vector3f{ 0.01f, 0.5f, 0.01f }, modifier->Area());
				++outStats.areaModifiers;
			}
		}
	}

	/** 部分更新 1 件: ゲームスレッドで集めた形のコピーと、種類ごとの作り直すタイル。ワーカーが結果を埋める。 */
	struct WorldNavigation::PendingRebuild final
	{
		nav::NavGeometry geometry{};
		TArray<nav::NavBounds> bounds{};
		std::vector<nav::NavBuildSettings> settings{};
		std::vector<TArray<nav::NavTileCoord>> tiles{};
		std::vector<nav::NavTileBuildResult> results{};
		std::vector<nav::NavBounds> areas{}; // 頼まれた箱(失敗したら _failedAreas へ)
		NavGeometryStats stats{};            // 集めた形の内訳(未ロードの形があったか)
		TaskHandle handle{};

		void Run()
		{
			for (size_t agent{ 0 }; agent < settings.size(); ++agent)
			{
				results[agent] = nav::BuildNavMeshTiles(geometry, settings[agent], { bounds.GetData(), bounds.Num() },
					{ tiles[agent].GetData(), tiles[agent].Num() });
			}
		}
	};

	void WorldNavigation::ForEachInstanceImpl(void (*visit)(WorldNavigation&, void*), void* context)
	{
		// visit の中で登録が変わっても壊れないよう、写しを辿る。
		const std::vector<WorldNavigation*> snapshot{ Instances() };
		for (WorldNavigation* navigation : snapshot)
		{
			visit(*navigation, context);
		}
	}

	WorldNavigation::WorldNavigation(World& world, TickScheduler* tickScheduler)
		: WorldBindingSubsystem{ world } // 観測者と変更の購読は基底(RAII)
	{
		SetAgentTypes({});
		if (tickScheduler != nullptr)
		{
			// 描画するだけ(PostRender の前に積めばよい)。Update 位相の最後。
			_tick.BindLambda([this](const TickInfo&)
				{
					Update();
					DrawDebug();
				});
			_tick.SetGroup(TickGroup::Update);
			_tick.SetPriority(1000);
			_tick.SetDebugName(u8"NavigationDebugDraw");
			tickScheduler->Register(_tick);
		}
	}

	WorldNavigation::~WorldNavigation() = default;

	void WorldNavigation::Initialize(WorldSubsystemCollection& collection)
	{
		WorldSubsystem::Initialize(collection);
		Instances().push_back(this);
	}

	void WorldNavigation::Deinitialize()
	{
		if (_pending != nullptr)
		{
			_pending->handle.Wait(); // 走っている作り直しが形のコピーを読み終えるまで待つ(結果は捨てる)
			_pending.reset();
		}
		_dirtyAreas.clear();
		std::vector<WorldNavigation*>& instances{ Instances() };
		instances.erase(std::remove(instances.begin(), instances.end(), this), instances.end());
		for (AgentNavigation& agent : _agents)
		{
			agent.query.reset();
			agent.navMesh->Reset();
		}
		WorldSubsystem::Deinitialize();
	}

	namespace
	{
		[[nodiscard]] NavAgentType DefaultAgentType()
		{
			NavAgentType type{};
			type.name = u8"Default";
			return type;
		}
	}

	void WorldNavigation::SetAgentTypes(const Span<const NavAgentType> agentTypes)
	{
		_agents.clear();
		if (agentTypes.empty())
		{
			_agents.emplace_back().type = DefaultAgentType();
		}
		for (const NavAgentType& type : agentTypes)
		{
			_agents.emplace_back().type = type;
		}
		for (AgentNavigation& agent : _agents)
		{
			agent.navMesh = std::make_unique<nav::NavMesh>();
		}
	}

	const NavAgentType& WorldNavigation::GetAgentType(const uint32_t agent) const
	{
		ZEN_ASSERT(agent < _agents.size());
		return _agents[agent].type;
	}

	bool WorldNavigation::FindAgentType(const StringView name, uint32_t& outAgent) const
	{
		for (uint32_t i{ 0 }; i < _agents.size(); ++i)
		{
			if (StringView{ _agents[i].type.name } == name)
			{
				outAgent = i;
				return true;
			}
		}
		return false;
	}

	bool WorldNavigation::Rebuild()
	{
		ProcessBindRequests(); // 結線の同期点(増えた障害物を基準に入れる。頼まれた作り直しは下で全体の作り直しに畳む)
		// 走っている部分更新は捨てる(全体を作り直すので)。形と範囲は 1 回だけ集め、種類ごとに作る。
		if (_pending != nullptr)
		{
			_pending->handle.Wait();
			_pending.reset();
		}
		_dirtyAreas.clear();
		_failedAreas.clear();
		nav::NavGeometry geometry{};
		TArray<nav::NavBounds> bounds{};
		CollectWorldNavGeometry(GetWorld(), geometry, bounds, _lastStats);
		const Span<const nav::NavBounds> boundsView{ bounds.GetData(), bounds.Num() };
		bool allSucceeded{ true };
		for (uint32_t index{ 0 }; index < _agents.size(); ++index)
		{
			AgentNavigation& agent{ _agents[index] };
			agent.query.reset();
			agent.boundaryEdges.Reset();
			agent.innerEdges.Reset();
			agent.lastResult = nav::BuildNavMesh(geometry, agent.type.settings, boundsView);
			const nav::NavMeshBuildResult& result{ agent.lastResult };
			if (result.succeeded && agent.navMesh->Load(result.data))
			{
				RefreshAgent(index);
				ZEN_LOG(LogNavigation, Info,
					u8"ナビメッシュ [{}]: タイル {} / ポリゴン {}(形: プリミティブ {}・メッシュ {}・地形セクタ {}・範囲 {}、除外: 動く {}・クエリ専用 {}・Modifier {}・未ロード {})",
					agent.type.name, result.tileCount, result.polygonCount, _lastStats.primitiveColliders, _lastStats.meshColliders,
					_lastStats.terrainSectors, _lastStats.boundsVolumes, _lastStats.skippedDynamic, _lastStats.skippedQueryOnly,
					_lastStats.skippedByModifier, _lastStats.skippedNotLoaded);
			}
			else
			{
				agent.navMesh->Reset();
				allSucceeded = false;
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュ [{}] を作れない: {}(形: プリミティブ {}・メッシュ {}・地形セクタ {}・範囲 {}、未ロード {})",
					agent.type.name, result.error, _lastStats.primitiveColliders, _lastStats.meshColliders, _lastStats.terrainSectors,
					_lastStats.boundsVolumes, _lastStats.skippedNotLoaded);
			}
		}
		ResetObstacleBaseline(); // 今の障害物の位置を基準にする(作り直した直後に「動いた」と数えない)
		return allSucceeded;
	}

	void WorldNavigation::RefreshAgent(const uint32_t index)
	{
		AgentNavigation& agent{ _agents[index] };
		agent.query = std::make_unique<nav::NavMeshQuery>(*agent.navMesh);
		for (uint32_t area{ 0 }; area < agent.type.areaCosts.size(); ++area)
		{
			const float cost{ agent.type.areaCosts[area] };
			if (cost > 0.0f)
			{
				agent.query->SetAreaCost(static_cast<nav::NavAreaId>(area), cost);
			}
		}
		agent.edgesDirty = true; // 描くときに作る(DrawDebug)
	}

	void WorldNavigation::RequestRebuild(const nav::NavBounds& area)
	{
		_dirtyAreas.push_back(area);
	}

	bool WorldNavigation::IsRelevant(const EntityComponent& component) const
	{
		return Cast<const NavObstacleComponent>(&component) != nullptr;
	}

	WorldBindingSubsystem::BindResult WorldNavigation::Bind(const EntityHandle id, Entity& entity)
	{
		if (entity.FindComponentByType<NavObstacleComponent>() == nullptr)
		{
			Unbind(id); // 最後の NavObstacle が外れた後の結線し直し = 追跡は要らない
			return BindResult::NotNeeded;
		}
		// 箱は Entity 単位(同じ Entity に 2 個以上あれば最初の個体 = CollectWorldNavGeometry が入れる障害物と同じ個体)。
		TrackObstacle(id, entity);
		return BindResult::Bound;
	}

	void WorldNavigation::Unbind(const EntityHandle id)
	{
		const auto it{ _obstacleBoxes.find(static_cast<uint64_t>(id)) };
		if (it != _obstacleBoxes.end())
		{
			RequestRebuild(it->second); // 消えた = 基準の箱にかかるタイルを作り直す(穴を消す)
			_obstacleBoxes.erase(it);
		}
	}

	WorldBindingSubsystem::ChangeAction WorldNavigation::OnBoundEntityChanged(const EntityHandle id, Entity& entity, const EntityChangeRecord& /*change*/)
	{
		// 姿勢(親の移動を含む)と欄(HalfExtents)のどちらでも箱を取り直す(安い)。閾値未満なら基準は動かさない。
		TrackObstacle(id, entity);
		return ChangeAction::Live;
	}

	void WorldNavigation::TrackObstacle(const EntityHandle id, Entity& entity)
	{
		const NavObstacleComponent* const obstacle{ entity.FindComponentByType<NavObstacleComponent>() };
		if (obstacle == nullptr)
		{
			return;
		}
		const nav::NavBounds box{ ObstacleBoxOf(ComputeWorldTransform(GetWorld(), id), *obstacle) };
		const uint64_t raw{ static_cast<uint64_t>(id) };
		const auto baseline{ _obstacleBoxes.find(raw) };
		if (baseline == _obstacleBoxes.end())
		{
			RequestRebuild(box); // 増えた
			_obstacleBoxes.emplace(raw, box);
		}
		else if (!SameBox(baseline->second, box))
		{
			// 基準(最後に作り直したときの箱)から閾値以上動いた = 基準と今の箱をまとめて作り直し、基準を今へ進める。
			// 閾値未満なら基準は動かさない(小刻みな移動が累積したら作り直す)。
			RequestRebuild(Union(baseline->second, box));
			baseline->second = box;
		}
	}

	void WorldNavigation::ResetObstacleBaseline()
	{
		World& world{ GetWorld() };
		for (auto& [raw, box] : _obstacleBoxes)
		{
			const EntityHandle id{ raw };
			Entity* const entity{ world.GetEntity(id) };
			const NavObstacleComponent* const obstacle{ entity != nullptr ? entity->FindComponentByType<NavObstacleComponent>() : nullptr };
			if (obstacle != nullptr)
			{
				box = ObstacleBoxOf(ComputeWorldTransform(world, id), *obstacle);
			}
		}
	}

	bool WorldNavigation::HasPendingRebuild() const noexcept
	{
		return _pending != nullptr || !_dirtyAreas.empty();
	}

	void WorldNavigation::Update()
	{
		bool anyNavMesh{ false };
		for (const AgentNavigation& agent : _agents)
		{
			anyNavMesh = anyNavMesh || agent.navMesh->IsLoaded();
		}
		ProcessBindRequests(); // 結線の同期点: 障害物の増減・移動(変更通知)から作り直しを頼む。ナビが無くても基準は保つ
		if (!anyNavMesh)
		{
			_dirtyAreas.clear(); // まだ 1 度も作っていない(部分更新は全体の作り直しの後から。頼まれた箱は全体の作り直しに畳まれる)
			return;
		}
		if (_pending != nullptr)
		{
			if (!_pending->handle.IsComplete())
			{
				return;
			}
			FinishPendingRebuild();
		}
		if (!_dirtyAreas.empty())
		{
			StartPendingRebuild();
		}
	}

	void WorldNavigation::StartPendingRebuild()
	{
		// 形はゲームスレッドで集めてコピーを渡す(ワーカーは World に触らない)。タイルは種類ごとに、頼まれた箱にかかるもの全部。
		auto pending{ std::make_unique<PendingRebuild>() };
		CollectWorldNavGeometry(GetWorld(), pending->geometry, pending->bounds, pending->stats);
		for (const AgentNavigation& agent : _agents)
		{
			TArray<nav::NavTileCoord> tiles{};
			for (const nav::NavBounds& area : _dirtyAreas)
			{
				for (const nav::NavTileCoord& coord : nav::NavTilesOverlapping(agent.type.settings, area))
				{
					if (std::find(tiles.begin(), tiles.end(), coord) == tiles.end())
					{
						tiles.Add(coord);
					}
				}
			}
			pending->settings.push_back(agent.type.settings);
			pending->tiles.push_back(std::move(tiles));
		}
		pending->results.resize(_agents.size());
		pending->areas = std::move(_dirtyAreas);
		_dirtyAreas.clear();
		if (_tasks != nullptr)
		{
			PendingRebuild* raw{ pending.get() };
			pending->handle = _tasks->Launch(TaskDesc{ .name = u8"NavigationTileRebuild" }, [raw]() { raw->Run(); });
			_pending = std::move(pending);
			return;
		}
		pending->Run(); // TaskSystem が無ければ同期
		_pending = std::move(pending);
		FinishPendingRebuild();
	}

	void WorldNavigation::FinishPendingRebuild()
	{
		uint32_t replaced{ 0 };
		bool failed{ false };
		// 入力が揃っていない収集(未ロードの形がある・形が 1 つも無い = World がまだ組まれていない)の結果は、どのタイルにも当てない。
		// 未ロードの形がどのタイルにかかるかは分からないので、空のタイル(消える)も形の入ったタイル(欠けた形で作った)も信用できない。
		// 箱は失敗として残す(Rebuild で消える)。
		const NavGeometryStats& stats{ _pending->stats };
		const bool inputIncomplete{ stats.skippedNotLoaded > 0 || stats.primitiveColliders + stats.meshColliders + stats.terrainSectors == 0 };
		if (inputIncomplete)
		{
			ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュの形が揃っていないのでタイルを差し替えない(未ロード {}・形 {})", stats.skippedNotLoaded,
				stats.primitiveColliders + stats.meshColliders + stats.terrainSectors);
			_failedAreas.insert(_failedAreas.end(), _pending->areas.begin(), _pending->areas.end());
			_pending.reset();
			return;
		}
		for (uint32_t index{ 0 }; index < _agents.size() && index < _pending->results.size(); ++index)
		{
			AgentNavigation& agent{ _agents[index] };
			const nav::NavTileBuildResult& result{ _pending->results[index] };
			if (!agent.navMesh->IsLoaded())
			{
				continue;
			}
			if (!result.succeeded)
			{
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュ [{}] のタイルを作り直せない(元のまま): {}", agent.type.name, result.error);
				failed = true;
				continue;
			}
			if (!agent.navMesh->ReplaceTiles({ result.tiles.GetData(), result.tiles.Num() }))
			{
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュ [{}] のタイルを差し替えられない(足せなかったタイルは元へ戻した)", agent.type.name);
				failed = true;
			}
			else
			{
				replaced += static_cast<uint32_t>(result.tiles.Num());
			}
			RefreshAgent(index);
		}
		if (failed)
		{
			_failedAreas.insert(_failedAreas.end(), _pending->areas.begin(), _pending->areas.end());
		}
		ZEN_LOG(LogNavigation, Debug, u8"ナビメッシュのタイルを作り直した: {}", replaced);
		_pending.reset();
	}

	void WorldNavigation::FlushPendingRebuilds()
	{
		for (uint32_t guard{ 0 }; guard < 16 && HasPendingRebuild(); ++guard)
		{
			if (_pending != nullptr)
			{
				_pending->handle.Wait();
				FinishPendingRebuild();
			}
			if (!_dirtyAreas.empty())
			{
				StartPendingRebuild();
			}
		}
	}

	namespace
	{
		constexpr uint32_t kBakedMagic{ 0x424E4E5Au }; // 'ZNNB'
		constexpr uint32_t kBakedVersion{ 2 }; // v2: 種類ごとの構築の設定・保存したときの障害物の箱

		void AppendU32(std::vector<uint8_t>& bytes, const uint32_t value)
		{
			const size_t offset{ bytes.size() };
			bytes.resize(offset + sizeof(value));
			std::memcpy(bytes.data() + offset, &value, sizeof(value));
		}

		[[nodiscard]] bool ReadU32(const std::vector<uint8_t>& bytes, size_t& offset, uint32_t& value)
		{
			if (offset + sizeof(value) > bytes.size())
			{
				return false;
			}
			std::memcpy(&value, bytes.data() + offset, sizeof(value));
			offset += sizeof(value);
			return true;
		}

		[[nodiscard]] std::filesystem::path ToPath(const StringView path)
		{
			return std::filesystem::path{ std::u8string_view{ path.GetData(), path.Len() } };
		}
	}

	bool WorldNavigation::SaveToFile(const StringView path) const
	{
		// 形式 v2: 'ZNNB' / 版 / 種類の数 / 種類ごとに(名前の長さ・名前 UTF-8・設定の大きさ・NavBuildSettings・データの長さ・NavMeshData)/
		//          障害物の箱の数 / 箱(NavBounds)。
		static_assert(std::is_trivially_copyable_v<nav::NavBuildSettings> && std::is_trivially_copyable_v<nav::NavBounds>);
		// 作り直しが残っている(頼んだ・走っている・失敗した)間は、ナビと障害物の箱の世代が揃わないので書かない。
		if (HasPendingRebuild() || HasFailedRebuild())
		{
			ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュの作り直しが残っているので書かない(FlushPendingRebuilds の後に保存する): {}", path);
			return false;
		}
		std::vector<uint8_t> bytes{};
		AppendU32(bytes, kBakedMagic);
		AppendU32(bytes, kBakedVersion);
		AppendU32(bytes, static_cast<uint32_t>(_agents.size()));
		for (const AgentNavigation& agent : _agents)
		{
			const nav::NavMeshData data{ agent.navMesh->Save() };
			AppendU32(bytes, static_cast<uint32_t>(agent.type.name.Len()));
			bytes.insert(bytes.end(), reinterpret_cast<const uint8_t*>(agent.type.name.GetData()),
				reinterpret_cast<const uint8_t*>(agent.type.name.GetData()) + agent.type.name.Len());
			AppendU32(bytes, static_cast<uint32_t>(sizeof(nav::NavBuildSettings)));
			const uint8_t* settings{ reinterpret_cast<const uint8_t*>(&agent.type.settings) };
			bytes.insert(bytes.end(), settings, settings + sizeof(nav::NavBuildSettings));
			AppendU32(bytes, static_cast<uint32_t>(data.bytes.Num()));
			bytes.insert(bytes.end(), data.bytes.GetData(), data.bytes.GetData() + data.bytes.Num());
		}
		AppendU32(bytes, static_cast<uint32_t>(_obstacleBoxes.size()));
		std::vector<std::pair<uint64_t, nav::NavBounds>> boxes{ _obstacleBoxes.begin(), _obstacleBoxes.end() };
		std::sort(boxes.begin(), boxes.end(), [](const auto& a, const auto& b) { return a.first < b.first; }); // 決定的な順
		for (const auto& [raw, box] : boxes)
		{
			const uint8_t* source{ reinterpret_cast<const uint8_t*>(&box) };
			bytes.insert(bytes.end(), source, source + sizeof(nav::NavBounds));
		}
		std::ofstream file{ ToPath(path), std::ios::binary | std::ios::trunc };
		if (!file)
		{
			ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュを書けない: {}", path);
			return false;
		}
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		ZEN_LOG(LogNavigation, Info, u8"ナビメッシュを書いた: {}({} バイト・種類 {})", path, bytes.size(), _agents.size());
		return file.good();
	}

	bool WorldNavigation::LoadFromFile(const StringView path)
	{
		std::ifstream file{ ToPath(path), std::ios::binary };
		if (!file)
		{
			ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュのファイルが無い: {}", path);
			return false;
		}
		const std::vector<uint8_t> bytes{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
		size_t offset{ 0 };
		uint32_t magic{ 0 };
		uint32_t version{ 0 };
		uint32_t count{ 0 };
		if (!ReadU32(bytes, offset, magic) || magic != kBakedMagic || !ReadU32(bytes, offset, version) || version != kBakedVersion
			|| !ReadU32(bytes, offset, count))
		{
			ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュのファイルの形式が違う: {}", path);
			return false;
		}
		// 1) 全部を読んで確かめる(この World の種類が全部あり、構築の設定が同じこと)。ここまでは何も変えない。
		struct Entry final
		{
			uint32_t agent{ 0 };
			nav::NavMeshData data{};
		};
		std::vector<Entry> entries{};
		std::vector<bool> found(_agents.size(), false);
		for (uint32_t i{ 0 }; i < count; ++i)
		{
			uint32_t nameLength{ 0 };
			if (!ReadU32(bytes, offset, nameLength) || offset + nameLength > bytes.size())
			{
				return false;
			}
			const String name{ StringView{ reinterpret_cast<const char8_t*>(bytes.data() + offset), nameLength } };
			offset += nameLength;
			uint32_t settingsSize{ 0 };
			if (!ReadU32(bytes, offset, settingsSize) || settingsSize != sizeof(nav::NavBuildSettings) || offset + settingsSize > bytes.size())
			{
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュのファイルの設定の形式が違う: {}", path);
				return false;
			}
			nav::NavBuildSettings settings{};
			std::memcpy(&settings, bytes.data() + offset, settingsSize);
			offset += settingsSize;
			uint32_t dataLength{ 0 };
			if (!ReadU32(bytes, offset, dataLength) || offset + dataLength > bytes.size())
			{
				return false;
			}
			uint32_t agentIndex{ 0 };
			if (!FindAgentType(name, agentIndex))
			{
				offset += dataLength;
				continue; // ファイルにある種類がこの World に無い(使わない)
			}
			if (std::memcmp(&settings, &_agents[agentIndex].type.settings, sizeof(nav::NavBuildSettings)) != 0)
			{
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュ [{}] の構築の設定がファイルと違う(大きさの違う種類のナビは使わない): {}", name, path);
				return false;
			}
			Entry entry{};
			entry.agent = agentIndex;
			entry.data.bytes.Resize(dataLength);
			std::memcpy(entry.data.bytes.GetData(), bytes.data() + offset, dataLength);
			offset += dataLength;
			found[agentIndex] = true;
			entries.push_back(std::move(entry));
		}
		uint32_t savedBoxCount{ 0 };
		if (!ReadU32(bytes, offset, savedBoxCount) || offset + static_cast<size_t>(savedBoxCount) * sizeof(nav::NavBounds) > bytes.size())
		{
			return false;
		}
		std::vector<nav::NavBounds> savedBoxes(savedBoxCount);
		if (savedBoxCount > 0)
		{
			std::memcpy(savedBoxes.data(), bytes.data() + offset, static_cast<size_t>(savedBoxCount) * sizeof(nav::NavBounds));
		}
		for (uint32_t agent{ 0 }; agent < found.size(); ++agent)
		{
			if (!found[agent])
			{
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュ [{}] がファイルに無い: {}", _agents[agent].type.name, path);
				return false;
			}
		}

		// 2) 全種類を一時のナビへ読む(ナビ本体の壊れもここで見つける)。1 つでも失敗したら何も変えない。
		std::vector<std::unique_ptr<nav::NavMesh>> loaded(_agents.size());
		for (Entry& entry : entries)
		{
			auto mesh{ std::make_unique<nav::NavMesh>() };
			if (entry.data.bytes.Num() == 0 || !mesh->Load(entry.data))
			{
				ZEN_LOG(LogNavigation, Warning, u8"ナビメッシュ [{}] のデータが壊れている(何も変えない): {}", _agents[entry.agent].type.name, path);
				return false;
			}
			loaded[entry.agent] = std::move(mesh);
		}

		// 3) 入れ替える。走っている部分更新は捨てる。
		if (_pending != nullptr)
		{
			_pending->handle.Wait();
			_pending.reset();
		}
		ProcessBindRequests(); // 結線の同期点(頼まれた作り直しは下の「今の箱」の作り直しに畳む)
		_dirtyAreas.clear();
		_failedAreas.clear();
		for (uint32_t agent{ 0 }; agent < _agents.size(); ++agent)
		{
			_agents[agent].query.reset();
			_agents[agent].navMesh = std::move(loaded[agent]);
			RefreshAgent(agent);
		}

		// 4) 焼いたナビに今の障害物を反映する: 保存したときの箱(古い穴)と今の箱にかかるタイルを作り直す。
		ResetObstacleBaseline();
		for (const nav::NavBounds& box : savedBoxes)
		{
			RequestRebuild(box);
		}
		for (const auto& [raw, box] : _obstacleBoxes)
		{
			RequestRebuild(box);
		}
		ZEN_LOG(LogNavigation, Info, u8"ナビメッシュを読んだ: {}(種類 {}・障害物の作り直し {})", path, count, savedBoxCount + _obstacleBoxes.size());
		return true;
	}

	const nav::NavMeshBuildResult& WorldNavigation::GetLastResult(const uint32_t agent) const
	{
		ZEN_ASSERT(agent < _agents.size());
		return _agents[agent].lastResult;
	}

	const nav::NavMesh& WorldNavigation::GetNavMesh(const uint32_t agent) const
	{
		ZEN_ASSERT(agent < _agents.size());
		return *_agents[agent].navMesh;
	}

	bool WorldNavigation::HasNavMesh(const uint32_t agent) const noexcept
	{
		return agent < _agents.size() && _agents[agent].navMesh->IsLoaded();
	}

	nav::NavPath WorldNavigation::FindPath(const Vector3f& start, const Vector3f& end, const uint32_t agent) const
	{
		if (agent >= _agents.size() || _agents[agent].query == nullptr)
		{
			return nav::NavPath{};
		}
		return _agents[agent].query->FindPath(start, end);
	}

	bool WorldNavigation::FindNearestPoint(const Vector3f& point, Vector3f& outPoint, const uint32_t agent) const
	{
		return agent < _agents.size() && _agents[agent].query != nullptr && _agents[agent].query->FindNearestPoint(point, outPoint);
	}

	nav::NavRaycastHit WorldNavigation::Raycast(const Vector3f& start, const Vector3f& end, const uint32_t agent) const
	{
		if (agent >= _agents.size() || _agents[agent].query == nullptr)
		{
			return nav::NavRaycastHit{};
		}
		return _agents[agent].query->Raycast(start, end);
	}

	void WorldNavigation::DrawDebug() const
	{
		// 描き先 = この World の描画シーンのキュー(そのシーンのビューにだけ出る)。描画の添付が無ければ描かない。
		DebugDrawQueue* const queue{ GetWorld().DebugDrawSink() };
		if (queue == nullptr || GCVarNavDraw.Get() == 0 || _agents.empty() || !_agents[kDefaultAgent].navMesh->IsLoaded())
		{
			return;
		}
		// 先頭の種類だけ描く。面から少し浮かせる(床と重なってちらつかない)。
		const AgentNavigation& agent{ _agents[kDefaultAgent] };
		if (agent.edgesDirty)
		{
			agent.boundaryEdges.Reset();
			agent.innerEdges.Reset();
			agent.navMesh->CollectDebugEdges(agent.boundaryEdges, agent.innerEdges);
			agent.edgesDirty = false;
		}
		const Vector3f lift{ 0.0f, 0.05f, 0.0f };
		const LinearColor boundary{ 1.0f, 0.55f, 0.1f, 1.0f };
		const LinearColor inner{ 0.2f, 0.85f, 0.3f, 1.0f };
		for (size_t i{ 0 }; i + 1 < agent.boundaryEdges.Num(); i += 2)
		{
			queue->Line(agent.boundaryEdges[i] + lift, agent.boundaryEdges[i + 1] + lift, boundary);
		}
		for (size_t i{ 0 }; i + 1 < agent.innerEdges.Num(); i += 2)
		{
			queue->Line(agent.innerEdges[i] + lift, agent.innerEdges[i + 1] + lift, inner);
		}
	}
}

// この TU の静的登録子(型キー・コンソール)を消させないリンクアンカー(NavigationIntegrationModule.cpp が ZEN_PULL_TU で参照)。
ZEN_STATIC_REGISTRATION_TU(NavigationIntegrationWorldNavigation)
