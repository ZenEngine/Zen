#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnPhysicsIntegration/PhysicsShapeCache.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/MeshCollisionView.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// Collision.md S1(物理 bulk の独立 residency / 4 状態 CollisionData / lease / 描画 strip)と
// S2(形状ハンドル API / PhysicsShapeCache の共有・世代・非同期構築)のヘッドレス検証。
namespace zen
{
	namespace
	{
		constexpr float kDt{ 1.0f / 60.0f };

		/** RenderMeshData をテンポラリ .znasset 経由で cooked ResStaticMesh にする(ランタイムと同じ復号経路)。 */
		[[nodiscard]] ResStaticMesh* CreateMeshResource(const RenderMeshData& mesh, const Guid& guid,
			const MeshWriteOptions& options = {})
		{
			const zen::test::TempDirectory scratch{ "ZenPhysicsShapeCacheTest" };
			const std::u8string path{
				(scratch / "ZenPhysicsShapeCacheTest.znasset").u8string() };
			if (!WriteMeshAssetFile(path.c_str(), guid, mesh, options))
			{
				return nullptr;
			}
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			ProductStorage payload{};
			if (!header || !ReadAssetPayload(path.c_str(), *header, payload))
			{
				return nullptr;
			}
			auto* resource{ new ResStaticMesh{} };
			resource->AddRef();
			resource->SetSourceGuid(guid);
			ResourceLoadContext loadCtx{ std::move(payload), *header, path.c_str() };
			const bool loaded{ resource->LoadProduct(loadCtx) };
			std::filesystem::remove(path);
			if (!loaded)
			{
				resource->Release();
				return nullptr;
			}
			return resource;
		}

		/** 半辺 half の立方体 1 ハル + ダミー三角形(描画)のメッシュ。 */
		[[nodiscard]] RenderMeshData MakeCubeHullMesh(float half)
		{
			RenderMeshData mesh{};
			mesh.vertices = {
				StaticMeshVertex{ { -half, -half, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
				StaticMeshVertex{ { half, -half, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
				StaticMeshVertex{ { 0.0f, half, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 1.0f } } };
			mesh.indices = { 0, 1, 2 };
			mesh.subMeshes = { StaticMeshSubMesh{ 0, 3, 0 } };
			mesh.boundsMin = Vector3f{ -half, -half, -half };
			mesh.boundsMax = Vector3f{ half, half, half };
			mesh.collisionHulls = { CollisionHullRange{ 0, 8 } };
			for (int corner = 0; corner < 8; ++corner)
			{
				mesh.collisionHullPoints.push_back(CollisionHullPoint{
					(corner & 1) != 0 ? half : -half,
					(corner & 2) != 0 ? half : -half,
					(corner & 4) != 0 ? half : -half });
			}
			return mesh;
		}

		/** 床クアッド(y=0・±extent)。complex(トライメッシュ)を当たり判定にする。 */
		[[nodiscard]] RenderMeshData MakeFloorMesh(float extent)
		{
			RenderMeshData mesh{};
			mesh.vertices = {
				StaticMeshVertex{ { -extent, 0.0f, -extent }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
				StaticMeshVertex{ { extent, 0.0f, -extent }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
				StaticMeshVertex{ { extent, 0.0f, extent }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f } },
				StaticMeshVertex{ { -extent, 0.0f, extent }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f } } };
			mesh.indices = { 0, 2, 1, 0, 3, 2 };
			mesh.subMeshes = { StaticMeshSubMesh{ 0, 6, 0 } };
			mesh.boundsMin = Vector3f{ -extent, 0.0f, -extent };
			mesh.boundsMax = Vector3f{ extent, 0.0f, extent };
			mesh.collisionFlags = kCollisionFlagUseComplexAsSimple;
			BuildComplexCollision(mesh);
			return mesh;
		}

		EntityHandle SpawnMeshEntity(World& world, TResourcePtr<ResStaticMesh> mesh, const Vector3f& position,
			const Vector3f& scale, bool dynamic)
		{
			const EntityHandle id{ world.CreateEntity("Mesh") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, scale);
			entity->AddComponent(transform);
			auto* meshComponent{ new StaticMeshComponent{} };
			meshComponent->SetMesh(std::move(mesh));
			entity->AddComponent(meshComponent);
			entity->AddComponent(new MeshColliderComponent{}); // 当たり判定は明示 MeshCollider(D4)
			if (dynamic)
			{
				auto* rigidBody{ new RigidBodyComponent{} };
				rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
				entity->AddComponent(rigidBody);
			}
			world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			return id;
		}

		EntityHandle SpawnDynamicBox(World& world, const Vector3f& position)
		{
			const EntityHandle id{ world.CreateEntity("Box") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
			entity->AddComponent(collider);
			auto* rigidBody{ new RigidBodyComponent{} };
			rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
			entity->AddComponent(rigidBody);
			world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			return id;
		}

		struct AttachedWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };
			AttachedWorld()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
			}
			~AttachedWorld() { world.Subsystems().Deinitialize(); }
		};
	}

	//--- S1: residency / CollisionData 4 状態 / lease ---------------------------------------

	TEST(PhysicsShapeCacheTest, CollisionDataResolvesFourStates)
	{
		// Auto + 凸包あり → Simple/Ready。明示 Complex はデータ無し → NoShapeData。None → PolicyNone。
		ResStaticMesh* hull{ CreateMeshResource(MakeCubeHullMesh(0.5f), Guid::Generate()) };
		ASSERT_NE(hull, nullptr);
		EXPECT_EQ(hull->CollisionDefault(), CollisionDefaultPolicy::Auto);
		EXPECT_NE(hull->CollisionHash(), 0u);
		const uint64_t autoHash{ hull->CollisionHash() };
		{
			const MeshCollisionQuery q{ hull->CollisionData(MeshCollisionRequest::AssetDefault) };
			EXPECT_EQ(q.state, CollisionDataState::Ready);
			EXPECT_EQ(q.kind, CollisionShapeKind::Simple);
			EXPECT_EQ(q.hulls.size(), 1u);
			EXPECT_EQ(q.points.size(), 8u);
		}
		EXPECT_EQ(hull->CollisionData(MeshCollisionRequest::Complex).state, CollisionDataState::NoShapeData);
		EXPECT_EQ(hull->CollisionData(MeshCollisionRequest::None).state, CollisionDataState::PolicyNone);
		hull->Release();

		// 凸包も complex も無い Auto → PolicyNone(従来「当たらない」)。
		RenderMeshData bare{ MakeCubeHullMesh(0.5f) };
		bare.collisionHulls.clear();
		bare.collisionHullPoints.clear();
		ResStaticMesh* none{ CreateMeshResource(bare, Guid::Generate()) };
		ASSERT_NE(none, nullptr);
		EXPECT_EQ(none->CollisionData(MeshCollisionRequest::AssetDefault).state, CollisionDataState::PolicyNone);
		EXPECT_EQ(none->CollisionData(MeshCollisionRequest::Simple).state, CollisionDataState::NoShapeData);
		none->Release();

		// 既定方針 None を焼いたメッシュ: 凸包があっても AssetDefault は PolicyNone、明示 Simple は Ready。
		RenderMeshData policyNone{ MakeCubeHullMesh(0.5f) };
		policyNone.collisionDefault = static_cast<uint32_t>(CollisionDefaultPolicy::None);
		ResStaticMesh* off{ CreateMeshResource(policyNone, Guid::Generate()) };
		ASSERT_NE(off, nullptr);
		EXPECT_EQ(off->CollisionDefault(), CollisionDefaultPolicy::None);
		EXPECT_EQ(off->CollisionData(MeshCollisionRequest::AssetDefault).state, CollisionDataState::PolicyNone);
		EXPECT_EQ(off->CollisionData(MeshCollisionRequest::Simple).state, CollisionDataState::Ready);
		EXPECT_NE(off->CollisionHash(), autoHash); // 方針はハッシュに畳まれる(同じ凸包でも値が変わる)
		off->Release();
	}

	TEST(PhysicsShapeCacheTest, PhysicsBulkEvictsIndependentlyAndLeaseDefers)
	{
		ResStaticMesh* mesh{ CreateMeshResource(MakeCubeHullMesh(0.5f), Guid::Generate()) };
		ASSERT_NE(mesh, nullptr);
		ASSERT_TRUE(mesh->HasBulkResident());
		ASSERT_TRUE(mesh->HasPhysicsBulkResident());

		// 描画 bulk の evict(ブリッジの既存契約)は物理を巻き込まない。
		mesh->EvictBulk();
		EXPECT_FALSE(mesh->HasBulkResident());
		EXPECT_TRUE(mesh->HasPhysicsBulkResident());
		EXPECT_TRUE(mesh->MeshData()->vertices.empty());
		EXPECT_EQ(mesh->CollisionData(MeshCollisionRequest::AssetDefault).state, CollisionDataState::Ready);

		// リース中は物理 evict が延期される(false)。
		{
			const PhysicsBulkLease lease{ mesh->AcquirePhysicsBulkLease() };
			EXPECT_EQ(mesh->PhysicsBulkLeaseCount(), 1u);
			EXPECT_FALSE(mesh->EvictPhysicsBulk());
			EXPECT_TRUE(mesh->HasPhysicsBulkResident());
			EXPECT_TRUE(mesh->HasPendingPhysicsEvict());
			EXPECT_EQ(mesh->CollisionData(MeshCollisionRequest::AssetDefault).state, CollisionDataState::Ready);
		}
		// リース解放 → 延期分を flush すると evict される。
		EXPECT_EQ(mesh->PhysicsBulkLeaseCount(), 0u);
		EXPECT_TRUE(mesh->FlushDeferredPhysicsEvict());
		EXPECT_FALSE(mesh->HasPhysicsBulkResident());
		EXPECT_FALSE(mesh->HasPendingPhysicsEvict());
		// evict 後: 「凸包がある」ことは payload で分かるので NotLoaded(PolicyNone ではない)。
		EXPECT_EQ(mesh->CollisionData(MeshCollisionRequest::AssetDefault).state, CollisionDataState::NotLoaded);
		EXPECT_EQ(mesh->CollisionData(MeshCollisionRequest::None).state, CollisionDataState::PolicyNone);
		EXPECT_TRUE(mesh->MeshData()->collisionHullPoints.empty());
		EXPECT_EQ(mesh->MeshData()->collisionHulls.size(), 1u); // ハル表は常駐

		// AdoptBulk は欠けているグループだけ引き取る(fresh = 同 cook の再 decode)。
		ResStaticMesh* fresh{ CreateMeshResource(MakeCubeHullMesh(0.5f), mesh->SourceGuid()) };
		ASSERT_NE(fresh, nullptr);
		mesh->AdoptBulk(*fresh);
		EXPECT_TRUE(mesh->HasBulkResident());
		EXPECT_TRUE(mesh->HasPhysicsBulkResident());
		EXPECT_EQ(mesh->CollisionData(MeshCollisionRequest::AssetDefault).state, CollisionDataState::Ready);
		EXPECT_EQ(mesh->MeshData()->collisionHullPoints.size(), 8u);
		fresh->Release();
		mesh->Release();
	}

	TEST(PhysicsShapeCacheTest, StrippedProductLoadsWithoutRenderDataAndBinds)
	{
		// Server profile: 描画 bulk 無し。ロードは成功し、物理は当たる。ブリッジは hasRenderData=false を見て GPU 化しない。
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f), Guid::Generate(),
			MeshWriteOptions{ .stripRenderData = true }) };
		ASSERT_NE(floor, nullptr);
		ASSERT_NE(floor->MeshData(), nullptr);
		EXPECT_FALSE(floor->MeshData()->hasRenderData);
		EXPECT_TRUE(floor->MeshData()->vertices.empty());
		EXPECT_EQ(floor->VertexCount(), 0u);
		EXPECT_FALSE(floor->HasBulkResident()); // 描画グループは最初から非常駐
		EXPECT_TRUE(floor->HasPhysicsBulkResident());
		EXPECT_NEAR(floor->BoundsMax().GetX(), 10.0f, 1e-5f);
		{
			const MeshCollisionQuery q{ floor->CollisionData(MeshCollisionRequest::AssetDefault) };
			EXPECT_EQ(q.state, CollisionDataState::Ready);
			EXPECT_EQ(q.kind, CollisionShapeKind::Complex);
			EXPECT_EQ(q.complexIndices.size(), 6u);
		}
		{
			AttachedWorld attached{};
			(void)SpawnMeshEntity(attached.world, TResourcePtr<ResStaticMesh>{ floor },
				Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, false);
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			const EntityHandle box{ SpawnDynamicBox(attached.world, Vector3f{ 0.0f, 3.0f, 0.0f }) };
			for (int i = 0; i < 240; ++i)
			{
				attached.physics->Step(kDt);
			}
			const TransformComponent* t{ attached.world.GetEntity(box)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(t->GetLocalTranslation().GetY(), 0.5f, 0.05f); // 描画無しの床に乗る
		}
		floor->Release();
	}

	//--- S2: 形状共有 / 世代 / 非同期 ---------------------------------------------------------

	TEST(PhysicsShapeCacheTest, ManyInstancesShareOneShapeAcrossScalesAndMotionTypes)
	{
		ResStaticMesh* hull{ CreateMeshResource(MakeCubeHullMesh(0.5f), Guid::Generate()) };
		ASSERT_NE(hull, nullptr);
		{
			AttachedWorld attached{};
			constexpr int kCount{ 300 };
			std::vector<EntityHandle> ids{};
			for (int i = 0; i < kCount; ++i)
			{
				// 一様/非一様スケール混在 + 一部 Dynamic。inner shape は 1 個で共有される(スケールはボディ側)。
				const float s{ 0.5f + 0.01f * static_cast<float>(i % 100) };
				const Vector3f scale{ s, (i % 3 == 0) ? s * 2.0f : s, s };
				ids.push_back(SpawnMeshEntity(attached.world, TResourcePtr<ResStaticMesh>{ hull },
					Vector3f{ static_cast<float>(i % 20) * 3.0f, 5.0f, static_cast<float>(i / 20) * 3.0f },
					scale, (i % 7 == 0)));
			}
			EXPECT_EQ(attached.physics->BindingCount(), static_cast<size_t>(kCount));
			EXPECT_EQ(attached.physics->ShapeCache().BuildCount(), 1u);          // 構築は 1 回
			EXPECT_EQ(attached.physics->ShapeCache().HitCount(), static_cast<uint32_t>(kCount - 1));
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 1u);
			EXPECT_EQ(attached.physics->Physics().ShapeCount(), 1u);
			// 数ステップ回して落ちないこと(ScaledShape 経由の Dynamic 質量計算含む)。
			for (int i = 0; i < 10; ++i)
			{
				attached.physics->Step(kDt);
			}
			// 全エンティティを外すと参照 0 → 形状も解放される。
			for (const EntityHandle id : ids)
			{
				attached.world.DestroyEntity(id);
				attached.world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
			}
			EXPECT_EQ(attached.physics->BindingCount(), 0u);
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 0u);
			EXPECT_EQ(attached.physics->Physics().ShapeCount(), 0u);
		}
		hull->Release();
	}

	TEST(PhysicsShapeCacheTest, NewCollisionGenerationGetsNewEntryAndOldOneRetires)
	{
		// 同じ Guid で凸包を作り直した(hot reload 相当の新世代)= collisionHash が変わり別エントリになる。
		const Guid guid{ Guid::Generate() };
		ResStaticMesh* v1{ CreateMeshResource(MakeCubeHullMesh(0.5f), guid) };
		ResStaticMesh* v2{ CreateMeshResource(MakeCubeHullMesh(1.0f), guid) };
		ASSERT_NE(v1, nullptr);
		ASSERT_NE(v2, nullptr);
		ASSERT_NE(v1->CollisionHash(), v2->CollisionHash());
		{
			AttachedWorld attached{};
			const EntityHandle a{ SpawnMeshEntity(attached.world, TResourcePtr<ResStaticMesh>{ v1 },
				Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, false) };
			const EntityHandle b{ SpawnMeshEntity(attached.world, TResourcePtr<ResStaticMesh>{ v1 },
				Vector3f{ 3.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, false) };
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 1u);
			// a を新世代へ差し替えて再結線 → 新エントリ。旧エントリは b が参照中なので残る。
			attached.world.GetEntity(a)->FindComponentByType<StaticMeshComponent>()->SetMesh(TResourcePtr<ResStaticMesh>{ v2 });
			attached.physics->SyncBindings(); // メッシュ源の変更 = 同期点で Rebind
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 2u);
			EXPECT_EQ(attached.physics->ShapeCache().BuildCount(), 2u);
			// b も新世代へ → 旧エントリの参照 0 → 破棄され 1 個に戻る。
			attached.world.GetEntity(b)->FindComponentByType<StaticMeshComponent>()->SetMesh(TResourcePtr<ResStaticMesh>{ v2 });
			attached.physics->SyncBindings();
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 1u);
			EXPECT_EQ(attached.physics->Physics().ShapeCount(), 1u);
			EXPECT_EQ(attached.physics->BindingCount(), 2u);
		}
		v2->Release();
		v1->Release();
	}

	TEST(PhysicsShapeCacheTest, AsyncBuildBindsAfterPollAndHoldsLeaseWhileBuilding)
	{
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f), Guid::Generate()) };
		ASSERT_NE(floor, nullptr);
		TaskSystem tasks{ TaskSystemDesc{ .workerCount = 1, .debugName = u8"PhysicsShapeCacheTest" } };
		{
			AttachedWorld attached{};
			attached.physics->SetTaskSystem(&tasks);
			(void)SpawnMeshEntity(attached.world, TResourcePtr<ResStaticMesh>{ floor },
				Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, false);
			// 構築はワーカー = Ready 時点では未結線(pending)。lease が evict を止めている(完了前なら)。
			EXPECT_EQ(attached.physics->BindingCount(), 0u);
			EXPECT_EQ(attached.physics->ShapeCache().BuildCount(), 1u);
			// Poll(Step 冒頭)で完了分を登録して結線。完了待ちは上限付きで回す。
			const auto deadline{ std::chrono::steady_clock::now() + std::chrono::seconds(10) };
			while (attached.physics->BindingCount() == 0 && std::chrono::steady_clock::now() < deadline)
			{
				attached.physics->Step(kDt);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			EXPECT_EQ(attached.physics->ShapeCache().PendingCount(), 0u);
			EXPECT_EQ(floor->PhysicsBulkLeaseCount(), 0u); // 登録で job(lease)が解放される
			EXPECT_TRUE(floor->EvictPhysicsBulk());         // 以後は evict できる(形状は Jolt 側にコピー済み)
			// evict 済みでも既存ボディは当たる(箱が床に乗る)。
			const EntityHandle box{ SpawnDynamicBox(attached.world, Vector3f{ 0.0f, 3.0f, 0.0f }) };
			for (int i = 0; i < 240; ++i)
			{
				attached.physics->Step(kDt);
			}
			const TransformComponent* t{ attached.world.GetEntity(box)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(t->GetLocalTranslation().GetY(), 0.5f, 0.05f);
		}
		tasks.Shutdown();
		floor->Release();
	}

	TEST(PhysicsShapeCacheTest, AsyncBuildResultIsDiscardedWhenAllUsersLeave)
	{
		// 構築中に全参照が離れた(hot reload で新世代へ移った等)= 完了結果は登録せず捨てる(§3-3-a)。
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f), Guid::Generate()) };
		ASSERT_NE(floor, nullptr);
		TaskSystem tasks{ TaskSystemDesc{ .workerCount = 1, .debugName = u8"PhysicsShapeCacheTest" } };
		{
			AttachedWorld attached{};
			attached.physics->SetTaskSystem(&tasks);
			const EntityHandle id{ SpawnMeshEntity(attached.world, TResourcePtr<ResStaticMesh>{ floor },
				Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, false) };
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 1u);
			attached.world.DestroyEntity(id); // 構築完了前後どちらでも参照 0 になる
			attached.world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
			const auto deadline{ std::chrono::steady_clock::now() + std::chrono::seconds(10) };
			while (attached.physics->ShapeCache().EntryCount() != 0 && std::chrono::steady_clock::now() < deadline)
			{
				attached.physics->Step(kDt);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			EXPECT_EQ(attached.physics->ShapeCache().EntryCount(), 0u);
			EXPECT_EQ(attached.physics->ShapeCache().DiscardCount(), 1u);
			EXPECT_EQ(attached.physics->Physics().ShapeCount(), 0u);
			EXPECT_EQ(attached.physics->BindingCount(), 0u);
			EXPECT_EQ(floor->PhysicsBulkLeaseCount(), 0u);
		}
		tasks.Shutdown();
		floor->Release();
	}

	TEST(PhysicsShapeCacheTest, PhysicsWorldShapeHandleApiSharesInnerShape)
	{
		PhysicsWorld world{};
		PhysicsShapeDesc desc{};
		desc.type = PhysicsShapeType::Box;
		desc.halfExtents = Vector3f{ 0.5f, 0.5f, 0.5f };
		const PhysicsShapeId shape{ world.CreateShape(desc) };
		ASSERT_TRUE(shape.IsValid());
		EXPECT_EQ(world.ShapeCount(), 1u);
		PhysicsBodyDesc body{};
		body.motionType = PhysicsMotionType::Static;
		const PhysicsBodyId a{ world.CreateBody(shape, Vector3f{ 1.0f, 1.0f, 1.0f }, body) };
		const PhysicsBodyId b{ world.CreateBody(shape, Vector3f{ 2.0f, 1.0f, 0.5f }, body) };
		EXPECT_TRUE(a.IsValid());
		EXPECT_TRUE(b.IsValid());
		EXPECT_EQ(world.BodyCount(), 2u);
		// 形状ハンドルを先に解放してもボディは生きる(Jolt の参照カウント)。
		world.DestroyShape(shape);
		EXPECT_EQ(world.ShapeCount(), 0u);
		world.Step(kDt);
		EXPECT_EQ(world.BodyCount(), 2u);
		EXPECT_FALSE(world.CreateBody(shape, Vector3f{ 1.0f, 1.0f, 1.0f }, body).IsValid()); // 解放済み id
		// 無効な cooked は無効 id。
		PhysicsShapeDesc bad{};
		bad.type = PhysicsShapeType::ConvexHull; // 点なし
		EXPECT_FALSE(PhysicsWorld::CookShape(bad).IsValid());
		EXPECT_FALSE(world.CreateShape(bad).IsValid());
		world.DestroyBody(a);
		world.DestroyBody(b);
	}
}
