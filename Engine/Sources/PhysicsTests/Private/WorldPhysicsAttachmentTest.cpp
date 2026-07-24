#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <gtest/gtest.h>
#include <filesystem>

// World ⇄ 物理の結線(WorldPhysicsAttachment)のヘッドレス統合テスト。
// tick scheduler は使わず Step() を直接駆動する。
namespace zen
{
	namespace
	{
		/** TransformComponent + BoxCollider(+ 任意で RigidBody)を持つルートエンティティを作って完成通知する。 */
		EntityId SpawnBoxEntity(World& world, const Vector3f& position, const Vector3f& halfExtents,
			bool dynamic)
		{
			const EntityId id{ world.CreateEntity(dynamic ? "DynamicBox" : "StaticBox") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f },
				Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			entity->AddComponent(collider);
			if (dynamic)
			{
				auto* rigidBody{ new RigidBodyComponent{} };
				rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
				entity->AddComponent(rigidBody);
			}
			world.NotifyEntityReady(id);
			return id;
		}

		/**
		* 床クアッド(y=0・±extent)の cooked ResStaticMesh をテンポラリ .znasset 経由で作る
		* (WriteMeshAssetFile → header/payload 読み → Serialize = ランタイムと同じ復号経路)。
		* 戻り値は AddRef 済み(owner 無し Resource は 0 参照で自己 delete するため呼び出し側が Release)。
		*/
		/** RenderMeshData をテンポラリ .znasset 経由で cooked ResStaticMesh にする(ランタイムと同じ復号経路)。 */
		[[nodiscard]] ResStaticMesh* CreateMeshResource(const RenderMeshData& mesh)
		{
			const std::u8string path{
				(std::filesystem::temp_directory_path() / L"ZenPhysicsMeshCollisionTest.znasset").u8string() };
			const Guid guid{ Guid::Generate() };
			if (!WriteMeshAssetFile(path.c_str(), guid, mesh))
			{
				return nullptr;
			}
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			std::vector<std::byte> payload;
			if (!header || !ReadAssetPayload(path.c_str(), *header, payload))
			{
				return nullptr;
			}
			auto* resource{ new ResStaticMesh{} };
			resource->AddRef();
			resource->SetSourceGuid(guid);
			const bool loaded{ resource->Serialize(
				ResourceLoadContext{ Span<const std::byte>{ payload }, *header, path.c_str() }) };
			std::filesystem::remove(path);
			if (!loaded)
			{
				resource->Release();
				return nullptr;
			}
			return resource;
		}

		[[nodiscard]] ResStaticMesh* MakeFloorMeshResource(float extent)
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
			// トライメッシュを当たり判定に使うのはアセット明示 opt-in(既定 = コリジョン無し)。
			// cook と同じく complex 専用トライメッシュ(位置 weld 済み)を焼き込む(物理はこれを読む)。
			mesh.collisionFlags = kCollisionFlagUseComplexAsSimple;
			BuildComplexCollision(mesh);
			return CreateMeshResource(mesh);
		}

		/** cooked 凸包(半辺 half の立方体 1 ハル)入りメッシュ。simple コリジョン経路の検証用。 */
		[[nodiscard]] ResStaticMesh* MakeCubeHullMeshResource(float half)
		{
			RenderMeshData mesh{};
			// 描画ジオメトリは最小のダミー三角形(コリジョンは凸包が担う)。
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
			return CreateMeshResource(mesh);
		}

		/** TransformComponent + StaticMesh(コリジョン内包)を持つエンティティを作って完成通知する。 */
		EntityId SpawnMeshFloorEntity(World& world, StaticMeshComponent*& outMeshComponent,
			TResourcePtr<ResStaticMesh> mesh)
		{
			const EntityId id{ world.CreateEntity("MeshFloor") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			entity->AddComponent(transform);
			auto* meshComponent{ new StaticMeshComponent{} };
			meshComponent->SetMesh(std::move(mesh));
			entity->AddComponent(meshComponent);
			outMeshComponent = meshComponent;
			world.NotifyEntityReady(id);
			return id;
		}
	}

	TEST(WorldPhysicsAttachmentTest, StaticMeshCollisionBindsAndSupportsDynamicBox)
	{
		ResStaticMesh* floorMesh{ MakeFloorMeshResource(10.0f) };
		ASSERT_NE(floorMesh, nullptr);
		{
			World world{};
			world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

			// 解決済みメッシュ参照 → Ready で即結線(メッシュ内包コリジョン)。
			StaticMeshComponent* meshComponent{ nullptr };
			const EntityId floor{ SpawnMeshFloorEntity(world, meshComponent,
				TResourcePtr<ResStaticMesh>{ floorMesh }) };
			EXPECT_EQ(physics.BindingCount(), 1u);

			// 動的箱がメッシュ床(y=0)の上で静止する。
			const EntityId box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f },
				Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
			for (int i = 0; i < 240; ++i)
			{
				physics.Step(1.0f / 60.0f);
			}
			const TransformComponent* boxTransform{
				world.GetEntity(box)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(boxTransform->GetLocalTranslation().GetY(), 0.5f, 0.05f);

			// collisionEnabled=false で再結線 → メッシュ床のボディが消える(箱だけ残る)。
			meshComponent->SetCollisionEnabled(false);
			physics.BindEntity(*world.GetEntity(floor), floor);
			EXPECT_EQ(physics.BindingCount(), 1u);

			world.Subsystems().Deinitialize();
		}
		floorMesh->Release();
	}

	TEST(WorldPhysicsAttachmentTest, StaticMeshWithoutCollisionDataDoesNotBind)
	{
		// 凸包未生成 & UseComplexAsSimple なし = コリジョン無し(UE と同じ「simple しか当たらない」意味論)。
		ResStaticMesh* mesh{ []
		{
			RenderMeshData data{};
			data.vertices = {
				StaticMeshVertex{ { -1.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
				StaticMeshVertex{ { 1.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
				StaticMeshVertex{ { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.5f, 1.0f } } };
			data.indices = { 0, 2, 1 };
			data.subMeshes = { StaticMeshSubMesh{ 0, 3, 0 } };
			return CreateMeshResource(data);
		}() };
		ASSERT_NE(mesh, nullptr);
		{
			World world{};
			world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

			StaticMeshComponent* meshComponent{ nullptr };
			(void)SpawnMeshFloorEntity(world, meshComponent, TResourcePtr<ResStaticMesh>{ mesh });
			EXPECT_EQ(physics.BindingCount(), 0u); // コリジョン未設定 = 結線されない
			physics.Step(1.0f / 60.0f);
			EXPECT_EQ(physics.BindingCount(), 0u); // pending にも積まれない(リトライで生えない)

			world.Subsystems().Deinitialize();
		}
		mesh->Release();
	}

	TEST(WorldPhysicsAttachmentTest, StaticMeshConvexHullSupportsDynamicBody)
	{
		ResStaticMesh* hullMesh{ MakeCubeHullMeshResource(0.5f) };
		ASSERT_NE(hullMesh, nullptr);
		{
			World world{};
			world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

			// 箱床(静的・上面 y=0)。
			(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);

			// cooked 凸包入りメッシュ + Dynamic RigidBody → 凸包で落下・静止・書き戻しまで通る。
			const EntityId body{ world.CreateEntity("HullBody") };
			Entity* entity{ world.GetEntity(body) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 3.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* meshComponent{ new StaticMeshComponent{} };
			meshComponent->SetMesh(TResourcePtr<ResStaticMesh>{ hullMesh });
			entity->AddComponent(meshComponent);
			auto* rigidBody{ new RigidBodyComponent{} };
			rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
			entity->AddComponent(rigidBody);
			world.NotifyEntityReady(body);
			EXPECT_EQ(physics.BindingCount(), 2u); // 凸包ありなので Dynamic でも結線される

			for (int i = 0; i < 240; ++i)
			{
				physics.Step(1.0f / 60.0f);
			}
			const TransformComponent* result{
				world.GetEntity(body)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(result->GetLocalTranslation().GetY(), 0.5f, 0.05f); // 半辺 0.5 の凸包が床上で静止

			world.Subsystems().Deinitialize();
		}
		hullMesh->Release();
	}

	TEST(WorldPhysicsAttachmentTest, StaticMeshCollisionWaitsForResourceResolve)
	{
		ResStaticMesh* floorMesh{ MakeFloorMeshResource(10.0f) };
		ASSERT_NE(floorMesh, nullptr);
		{
			World world{};
			world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

			// 未解決参照(Guid のみ)→ Ready 時点では結線されず pending。
			StaticMeshComponent* meshComponent{ nullptr };
			(void)SpawnMeshFloorEntity(world, meshComponent,
				TResourcePtr<ResStaticMesh>{ floorMesh->SourceGuid() });
			EXPECT_EQ(physics.BindingCount(), 0u);
			physics.Step(1.0f / 60.0f);
			EXPECT_EQ(physics.BindingCount(), 0u); // 未解決のまま = まだ生えない

			// 解決(描画収集の lazy 解決の書き戻しに相当)→ 次の Step で pending が結線される。
			meshComponent->SetMesh(TResourcePtr<ResStaticMesh>{ floorMesh });
			physics.Step(1.0f / 60.0f);
			EXPECT_EQ(physics.BindingCount(), 1u);

			world.Subsystems().Deinitialize();
		}
		floorMesh->Release();
	}

	TEST(WorldPhysicsAttachmentTest, DynamicBoxFallsAndWritesBackTransform)
	{
		World world{};
		{
			world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

			// 床(静的・上面 y=0)と、高さ 3m の動的箱。
			(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
			const EntityId box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f },
				Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
			EXPECT_EQ(physics.BindingCount(), 2u);

			int movedCount{ 0 };
			physics.SetEntityMovedCallback([&movedCount](EntityId) { ++movedCount; });

			// 3 秒ぶん(60Hz 固定ステップを 1/60 可変 dt で駆動)。
			for (int i = 0; i < 180; ++i)
			{
				physics.Step(1.0f / 60.0f);
			}

			// TransformComponent へ書き戻されている(半辺 0.5 → 静止 y ≈ 0.5)。
			const TransformComponent* transform{
				world.GetEntity(box)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.5f, 0.05f);
			EXPECT_GT(movedCount, 0);

			// エンティティ破棄 → 剛体も消える(WorldObserver 経由の自動後始末)。
			world.DestroyEntity(box);
			EXPECT_EQ(physics.BindingCount(), 1u);
			EXPECT_EQ(physics.Physics().BodyCount(), 1u);

			world.Subsystems().Deinitialize();
		}
	}

	TEST(WorldPhysicsAttachmentTest, ColliderOnlyEntityIsStatic)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		const EntityId block{ SpawnBoxEntity(world, Vector3f{ 0.0f, 5.0f, 0.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f }, false) };
		EXPECT_EQ(physics.BindingCount(), 1u);

		for (int i = 0; i < 60; ++i)
		{
			physics.Step(1.0f / 60.0f);
		}
		// Static は落ちない(transform も書き戻されない)。
		const TransformComponent* transform{
			world.GetEntity(block)->FindComponentByType<TransformComponent>() };
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 5.0f);

		world.Subsystems().Deinitialize();
	}

	TEST(WorldPhysicsAttachmentTest, CharacterWalksJumpsAndWritesBackTransform)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		// 床 + キャラクター(カプセル中心 y=1 でスポーン → 0.9 で接地)。
		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
		const EntityId player{ world.CreateEntity("Player") };
		{
			Entity* entity{ world.GetEntity(player) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
		}
		EXPECT_EQ(physics.CharacterCount(), 1u);

		// 着地 → 前進 1 秒(2 m/s)。
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.SetCharacterMoveVelocity(player, Vector3f{ 2.0f, 0.0f, 0.0f }));
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }

		const TransformComponent* transform{
			world.GetEntity(player)->FindComponentByType<TransformComponent>() };
		EXPECT_NEAR(transform->GetLocalTranslation().GetX(), 2.0f, 0.15f);
		EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.9f, 0.05f);
		PhysicsGroundState ground{};
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::OnGround);

		// ジャンプ → 空中 → 着地。
		ASSERT_TRUE(physics.SetCharacterMoveVelocity(player, Vector3f{ 0.0f, 0.0f, 0.0f }));
		ASSERT_TRUE(physics.RequestCharacterJump(player, 5.0f));
		for (int i = 0; i < 10; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::InAir);
		EXPECT_GT(world.GetEntity(player)->FindComponentByType<TransformComponent>()
			->GetLocalTranslation().GetY(), 1.0f);
		for (int i = 0; i < 120; ++i) { physics.Step(1.0f / 60.0f); }
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::OnGround);

		// 破棄でキャラクターも消える。
		world.DestroyEntity(player);
		EXPECT_EQ(physics.CharacterCount(), 0u);

		world.Subsystems().Deinitialize();
	}

	TEST(WorldPhysicsAttachmentTest, RaycastHitsBoundEntity)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);

		PhysicsRayHit hit{};
		ASSERT_TRUE(physics.Physics().CastRay(
			Vector3f{ 0.0f, 10.0f, 0.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 100.0f, hit));
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);

		world.Subsystems().Deinitialize();
	}
}
