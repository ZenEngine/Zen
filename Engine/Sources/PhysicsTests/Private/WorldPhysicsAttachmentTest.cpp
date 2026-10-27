#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <gtest/gtest.h>

#include <array>
#include <vector>
#include <filesystem>
#include <ZenTesting/TempDirectory.h>

// World ⇄ 物理の結線(WorldPhysicsAttachment)のヘッドレス統合テスト。
// tick scheduler は使わず Step() を直接駆動する。
namespace zen
{
	namespace
	{
		/** TransformComponent + BoxCollider(+ 任意で RigidBody)を持つルートエンティティを作って完成通知する。 */
		EntityHandle SpawnBoxEntity(World& world, const Vector3f& position, const Vector3f& halfExtents,
			bool dynamic)
		{
			const EntityHandle id{ world.CreateEntity(dynamic ? "DynamicBox" : "StaticBox") };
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
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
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
			const zen::test::TempDirectory scratch{ "ZenPhysicsMeshCollisionTest" };
			const std::u8string path{
				(scratch / "ZenPhysicsMeshCollisionTest.znasset").u8string() };
			const Guid guid{ Guid::Generate() };
			if (!WriteMeshAssetFile(path.c_str(), guid, mesh))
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

		/**
		* TransformComponent + StaticMesh + MeshCollider{AssetDefault} を持つエンティティを作って完成通知する
		* (Collision.md D4: 当たり判定は明示 MeshCollider。spawner が置く 3 コンポーネントと同じ)。
		*/
		EntityHandle SpawnMeshFloorEntity(World& world, StaticMeshComponent*& outMeshComponent,
			TResourcePtr<ResStaticMesh> mesh)
		{
			const EntityHandle id{ world.CreateEntity("MeshFloor") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			entity->AddComponent(transform);
			auto* meshComponent{ new StaticMeshComponent{} };
			meshComponent->SetMesh(std::move(mesh));
			entity->AddComponent(meshComponent);
			entity->AddComponent(new MeshColliderComponent{});
			outMeshComponent = meshComponent;
			world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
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
			const EntityHandle floor{ SpawnMeshFloorEntity(world, meshComponent,
				TResourcePtr<ResStaticMesh>{ floorMesh }) };
			EXPECT_EQ(physics.BindingCount(), 1u);

			// 動的箱がメッシュ床(y=0)の上で静止する。
			const EntityHandle box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f },
				Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
			for (int i = 0; i < 240; ++i)
			{
				physics.Step(1.0f / 60.0f);
			}
			const TransformComponent* boxTransform{
				world.GetEntity(box)->FindComponentByType<TransformComponent>() };
			EXPECT_NEAR(boxTransform->GetLocalTranslation().GetY(), 0.5f, 0.05f);

			// MeshCollider を None にして再結線 → メッシュ床のボディが消える(箱だけ残る)。
			world.GetEntity(floor)->FindComponentByType<MeshColliderComponent>()->SetMode(MeshCollisionMode::None);
			physics.SyncBindings(); // 変更 → 同期点で Rebind(当たる部品が無い = NotNeeded)
			EXPECT_EQ(physics.BindingCount(), 1u);
			// StaticMesh だけ(MeshCollider を外す)= 当たらない(暗黙経路なし。D4)。
			world.GetEntity(floor)->DestroyComponent(world.GetEntity(floor)->FindComponentByType<MeshColliderComponent>()->GetComponentHandle());
			world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
			physics.SyncBindings(); // Removing の後の結線し直し(残った部品 = StaticMesh だけ → 結線なし)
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
			const EntityHandle body{ world.CreateEntity("HullBody") };
			Entity* entity{ world.GetEntity(body) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 3.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* meshComponent{ new StaticMeshComponent{} };
			meshComponent->SetMesh(TResourcePtr<ResStaticMesh>{ hullMesh });
			entity->AddComponent(meshComponent);
			entity->AddComponent(new MeshColliderComponent{});
			auto* rigidBody{ new RigidBodyComponent{} };
			rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
			entity->AddComponent(rigidBody);
			world.NotifyEntityReady(body);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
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
			const EntityHandle box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f },
				Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
			EXPECT_EQ(physics.BindingCount(), 2u);

			int movedCount{ 0 };
			physics.SetEntityMovedCallback([&movedCount](EntityHandle) { ++movedCount; });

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
			world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
			EXPECT_EQ(physics.BindingCount(), 1u);
			EXPECT_EQ(physics.Physics().BodyCount(), 1u);

			world.Subsystems().Deinitialize();
		}
	}

	// スクリプトの World.CreateEntity と同じ順(Transform を付けて即 Ready)で作った後に、コライダーと剛体を足す。
	// 完成後の追加は同期点(Step の先頭)で結線され、外すと解除、付け直すとまた結線される(#51 / #96)。
	TEST(WorldPhysicsAttachmentTest, CollidersAddedAfterReadyBindAtSyncPointAndRebindWhenReadded)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		(void)world.Subsystems().Initialize();
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);

		const EntityHandle id{ world.CreateEntity("ScriptCreated") };
		Entity* entity{ world.GetEntity(id) };
		auto* transform{ new TransformComponent{} };
		transform->SetLocalTransform(Vector3f{ 0.0f, 3.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f });
		entity->AddComponent(transform);
		world.NotifyEntityReady(id);
		EXPECT_EQ(physics.BindingCount(), 1u) << "部品の無いエンティティは結線しない";

		const auto addBody = [entity]()
			{
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
				entity->AddComponent(collider);
				auto* rigidBody{ new RigidBodyComponent{} };
				rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
				entity->AddComponent(rigidBody);
			};
		addBody();
		physics.Step(1.0f / 60.0f); // 結線要求は同期点で処理される(SyncBindings を明示しない)
		EXPECT_EQ(physics.BindingCount(), 2u);
		for (int32_t i = 0; i < 180; ++i)
		{
			physics.Step(1.0f / 60.0f);
		}
		EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.5f, 0.05f) << "後から足した剛体が落ちて床に載る";

		// 外す → 解除。
		entity->DestroyComponentImmediate(entity->FindComponentByType<RigidBodyComponent>()->GetComponentHandle());
		entity->DestroyComponentImmediate(entity->FindComponentByType<BoxColliderComponent>()->GetComponentHandle());
		physics.Step(1.0f / 60.0f);
		EXPECT_EQ(physics.BindingCount(), 1u);
		EXPECT_EQ(physics.Physics().BodyCount(), 1u);

		// 付け直す → 再び結線され、高い所から落ちる。
		transform->SetLocalTransform(Vector3f{ 0.0f, 3.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f },
			Vector3f{ 1.0f, 1.0f, 1.0f });
		addBody();
		physics.Step(1.0f / 60.0f);
		EXPECT_EQ(physics.BindingCount(), 2u);
		for (int32_t i = 0; i < 180; ++i)
		{
			physics.Step(1.0f / 60.0f);
		}
		EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.5f, 0.05f);

		world.Subsystems().Deinitialize();
	}

	TEST(WorldPhysicsAttachmentTest, ColliderOnlyEntityIsStatic)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		const EntityHandle block{ SpawnBoxEntity(world, Vector3f{ 0.0f, 5.0f, 0.0f },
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

	/**
	* 標準の歩行(C# の CharacterWalking.Step と同じ式)をテストの中で固定ステップの前に回す。
	* エンジンは移動のロジックを持たない(CharacterPhysics.md §2)ので、C# の無いテストはこれで駆動する。
	*/
	struct TestWalker final
	{
		Vector3f move{ 0.0f, 0.0f, 0.0f };
		float pendingJump{ 0.0f };
	};

	void InstallTestWalker(WorldPhysicsAttachment& physics, const EntityHandle id, TestWalker& walker)
	{
		physics.SetPreStepCallback([&physics, id, &walker](const float dt)
			{
				WorldPhysicsAttachment::CharacterState state{};
				if (!physics.TryGetCharacterState(id, state))
				{
					return;
				}
				float vertical{ state.velocity.GetY() };
				if (state.groundState == PhysicsGroundState::OnGround)
				{
					vertical = walker.pendingJump > 0.0f ? walker.pendingJump : 0.0f;
				}
				else
				{
					vertical += physics.Physics().Gravity().GetY() * dt;
				}
				walker.pendingJump = 0.0f;
				(void)physics.SetCharacterVelocity(id, Vector3f{ walker.move.GetX(), vertical, walker.move.GetZ() });
			});
	}

	TEST(WorldPhysicsAttachmentTest, CharacterWalksJumpsAndWritesBackTransform)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };

		// 床 + キャラクター(カプセル中心 y=1 でスポーン → 0.9 で接地)。
		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
		const EntityHandle player{ world.CreateEntity("Player") };
		{
			Entity* entity{ world.GetEntity(player) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f },
				Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		EXPECT_EQ(physics.CharacterCount(), 1u);
		TestWalker walker{};
		InstallTestWalker(physics, player, walker);

		// 着地 → 前進 1 秒(2 m/s)。
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }
		walker.move = Vector3f{ 2.0f, 0.0f, 0.0f };
		for (int i = 0; i < 60; ++i) { physics.Step(1.0f / 60.0f); }

		const TransformComponent* transform{
			world.GetEntity(player)->FindComponentByType<TransformComponent>() };
		EXPECT_NEAR(transform->GetLocalTranslation().GetX(), 2.0f, 0.15f);
		EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.9f, 0.05f);
		PhysicsGroundState ground{};
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, ground));
		EXPECT_EQ(ground, PhysicsGroundState::OnGround);

		// ジャンプ → 空中 → 着地。
		walker.move = Vector3f{ 0.0f, 0.0f, 0.0f };
		walker.pendingJump = 5.0f;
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
		world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		EXPECT_EQ(physics.CharacterCount(), 0u);

		world.Subsystems().Deinitialize();
	}

	namespace
	{
		/** 途中の ASSERT で抜けても World のサブシステムを必ず畳む(畳まずに抜けると World の破棄の検査で落ち、失敗の報告が埋もれる)。 */
		struct SubsystemScope final
		{
			World& world;
			~SubsystemScope() { world.Subsystems().Deinitialize(); }
		};

		/** 床(上面 y = 0)とキャラクター(中心 y = spawnY)を置く。 */
		EntityHandle SpawnCharacterOnFloor(World& world, const float spawnY = 1.0f, const float x = 0.0f)
		{
			const EntityHandle player{ world.CreateEntity("Player") };
			Entity* entity{ world.GetEntity(player) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ x, spawnY, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			entity->AddComponent(new CharacterControllerComponent{});
			world.NotifyEntityReady(player);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			return player;
		}
	}

	/**
	* エンジンは移動のロジックを持たない: 与えた速度(3 成分)でそのまま解く。接地中でも上向きの速度を消さず、重力も足さない
	* (バネで斜め上へ打ち出す = 以前は「接地で垂直 0・水平だけ」に作り替えられていた)。
	*/
	TEST(WorldPhysicsAttachmentTest, CharacterUsesGivenVelocityAsIs)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		(void)world.Subsystems().Initialize();
		const SubsystemScope scope{ world };
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
		const EntityHandle player{ SpawnCharacterOnFloor(world) };
		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f })); // 着地させる
		for (int32_t i{ 0 }; i < 30; ++i) { physics.Step(1.0f / 60.0f); }
		WorldPhysicsAttachment::CharacterState start{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, start));
		ASSERT_EQ(start.groundState, PhysicsGroundState::OnGround);
		EXPECT_NEAR(start.groundNormal.GetY(), 1.0f, 1e-3f);
		EXPECT_NEAR(start.groundVelocity.GetX(), 0.0f, 1e-5f) << "静止した床の速度は 0";

		ASSERT_TRUE(physics.SetCharacterVelocity(player, Vector3f{ 3.0f, 6.0f, 0.0f })); // バネ: 斜め上
		for (int32_t i{ 0 }; i < 30; ++i) { physics.Step(1.0f / 60.0f); } // 0.5 秒
		WorldPhysicsAttachment::CharacterState after{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, after));
		EXPECT_NEAR(after.position.GetX() - start.position.GetX(), 1.5f, 0.02f);
		EXPECT_NEAR(after.position.GetY() - start.position.GetY(), 3.0f, 0.05f) << "上向きの速度が消された / 重力が足された";
		EXPECT_EQ(after.groundState, PhysicsGroundState::InAir);
	}

	/** 状態を保存して復元すると、同じ入力から同じ結果に戻る(決定的な再実行の口。CharacterPhysics.md §3)。 */
	TEST(WorldPhysicsAttachmentTest, CharacterSaveRestoreReplaysIdentically)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		(void)world.Subsystems().Initialize();
		const SubsystemScope scope{ world };
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
		(void)SpawnBoxEntity(world, Vector3f{ 3.0f, 0.5f, 0.0f }, Vector3f{ 0.5f, 0.5f, 2.0f }, false); // 当たる壁
		const EntityHandle player{ SpawnCharacterOnFloor(world) };
		TestWalker walker{};
		InstallTestWalker(physics, player, walker);
		for (int32_t i{ 0 }; i < 30; ++i) { physics.Step(1.0f / 60.0f); }

		const std::vector<uint8_t> saved{ physics.SaveCharacterState(player) };
		ASSERT_FALSE(saved.empty());
		const auto run = [&]()
		{
			walker.move = Vector3f{ 4.0f, 0.0f, 0.5f };
			walker.pendingJump = 4.0f;
			for (int32_t i{ 0 }; i < 60; ++i) { physics.Step(1.0f / 60.0f); } // 壁へぶつかりながら跳ぶ
			WorldPhysicsAttachment::CharacterState state{};
			EXPECT_TRUE(physics.TryGetCharacterState(player, state));
			return state;
		};
		const WorldPhysicsAttachment::CharacterState first{ run() };
		ASSERT_TRUE(physics.RestoreCharacterState(player, { saved.data(), saved.size() }));
		walker = TestWalker{};
		const WorldPhysicsAttachment::CharacterState second{ run() };
		EXPECT_EQ(first.position.GetX(), second.position.GetX());
		EXPECT_EQ(first.position.GetY(), second.position.GetY());
		EXPECT_EQ(first.position.GetZ(), second.position.GetZ());
		EXPECT_EQ(first.velocity.GetY(), second.velocity.GetY());

		std::vector<uint8_t> broken{ saved };
		broken.resize(broken.size() / 2);
		EXPECT_FALSE(physics.RestoreCharacterState(player, { broken.data(), broken.size() })) << "壊れた保存を受け入れた";
		std::vector<uint8_t> extra{ saved };
		extra.push_back(0x7F);
		EXPECT_FALSE(physics.RestoreCharacterState(player, { extra.data(), extra.size() })) << "余りのある保存を受け入れた";
	}

	/** 2 体を同じ入力で 2 回(別の World で)回すと、結果がビット一致する(更新の順が Entity の順で決まる)。 */
	TEST(WorldPhysicsAttachmentTest, CharactersAreDeterministicAcrossRuns)
	{
		const auto runOnce = []()
		{
			World world{};
			world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
			(void)world.Subsystems().Initialize();
			const SubsystemScope scope{ world };
			WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
			(void)SpawnBoxEntity(world, Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false);
			const EntityHandle a{ SpawnCharacterOnFloor(world, 1.0f, 0.0f) };
			const EntityHandle b{ SpawnCharacterOnFloor(world, 1.0f, 1.0f) }; // 押し合う距離
			for (int32_t i{ 0 }; i < 90; ++i)
			{
				(void)physics.SetCharacterVelocity(a, Vector3f{ 2.0f, -1.0f, 0.0f });
				(void)physics.SetCharacterVelocity(b, Vector3f{ -2.0f, -1.0f, 0.3f });
				physics.Step(1.0f / 60.0f);
			}
			WorldPhysicsAttachment::CharacterState sa{};
			WorldPhysicsAttachment::CharacterState sb{};
			EXPECT_TRUE(physics.TryGetCharacterState(a, sa));
			EXPECT_TRUE(physics.TryGetCharacterState(b, sb));
				return std::array<float, 6>{ sa.position.GetX(), sa.position.GetY(), sa.position.GetZ(), sb.position.GetX(), sb.position.GetY(),
				sb.position.GetZ() };
		};
		EXPECT_EQ(runOnce(), runOnce());
	}

	/** 瞬間移動は位置と Entity の Transform をその場で移す(次のステップを待たない)。 */
	TEST(WorldPhysicsAttachmentTest, CharacterTeleportMovesImmediately)
	{
		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		(void)world.Subsystems().Initialize();
		const SubsystemScope scope{ world };
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		const EntityHandle player{ SpawnCharacterOnFloor(world) };
		ASSERT_TRUE(physics.TeleportCharacter(player, Vector3f{ 10.0f, 5.0f, -3.0f }));
		WorldPhysicsAttachment::CharacterState state{};
		ASSERT_TRUE(physics.TryGetCharacterState(player, state));
		EXPECT_FLOAT_EQ(state.position.GetX(), 10.0f);
		const TransformComponent* transform{ world.GetEntity(player)->FindComponentByType<TransformComponent>() };
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetZ(), -3.0f);
		EXPECT_FALSE(physics.TeleportCharacter(EntityHandle{}, Vector3f{}));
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

	// tick 駆動の World は BeginPlay までシミュレーションしない(編集中の World に剛体/キャラクターが立っても
	// 落ちない = 編集状態を汚さない)。BeginPlay 後は進み、EndPlay で止まる。Step() 直接呼びは常に進む。
	TEST(WorldPhysicsAttachmentTest, TickDrivenSimulationRunsOnlyWhilePlaying)
	{
		World world{};
		TickScheduler scheduler{};
		world.Subsystems().Register<WorldPhysicsAttachment>(&scheduler);
		(void)world.Subsystems().Initialize();

		const EntityHandle box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
		const auto boxY = [&] { return world.GetEntity(box)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY(); };
		const auto tick = [&](const int frames)
		{
			for (int i = 0; i < frames; ++i)
			{
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = static_cast<uint64_t>(i + 1) });
			}
		};

		tick(60);
		EXPECT_FLOAT_EQ(boxY(), 3.0f); // 編集中: 落ちない

		world.Subsystems().BeginPlay();
		tick(60);
		EXPECT_LT(boxY(), 2.9f); // play 中: 重力で落ちる

		const float atStop{ boxY() };
		world.Subsystems().EndPlay();
		tick(60);
		EXPECT_FLOAT_EQ(boxY(), atStop); // 停止後: 止まる

		world.Subsystems().Deinitialize();
	}

	// デバッグ用 Pause/Step(Docs/Design/PlayPause.md §8): Pause 中は固定ステップも繰り越し時間も進まない。
	// Step 幅 = 固定刻み・ワールド倍率 1 なら、繰り越し時間が残っていても Step 1 回で固定ステップがちょうど 1 回。
	TEST(WorldPhysicsAttachmentTest, DebugPauseHoldsAndStepAdvancesExactlyOneFixedStep)
	{
		World world{};
		TickScheduler scheduler{};
		world.Subsystems().Register<WorldPhysicsAttachment>(&scheduler);
		world.Subsystems().Register<WorldGameClock>();
		(void)world.Subsystems().Initialize();
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		WorldGameClock& clock{ *FindGameClock(world) };
		const float fixedDelta{ physics.GetSettings().fixedDeltaSeconds };
		clock.SetFixedStep(fixedDelta, physics.GetSettings().maxStepsPerFrame);
		uint32_t steps{ 0 };
		physics.SetPreStepCallback([&steps](float) { ++steps; });

		const EntityHandle box{ SpawnBoxEntity(world, Vector3f{ 0.0f, 3.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
		const auto boxY = [&] { return world.GetEntity(box)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY(); };
		uint64_t frame{ 0 };
		const auto tick = [&](const float realDelta)
		{
			clock.BeginFrame(realDelta);
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = realDelta, .frameNumber = ++frame });
			clock.EndSimulation();
		};

		world.Subsystems().BeginPlay();
		for (int i = 0; i < 10; ++i)
		{
			tick(fixedDelta * 0.7f); // 繰り越し時間が 0 と固定刻みの間に残るように進める
		}
		ASSERT_GT(physics.Accumulator(), 0.0f);
		ASSERT_LT(physics.Accumulator(), fixedDelta);

		clock.SetPauseRequested(true);
		const uint32_t stepsAtPause{ steps };
		const float yAtPause{ boxY() };
		const float accumulatorAtPause{ physics.Accumulator() };
		for (int i = 0; i < 30; ++i)
		{
			tick(0.05f);
		}
		EXPECT_EQ(steps, stepsAtPause);
		EXPECT_FLOAT_EQ(boxY(), yAtPause);
		EXPECT_FLOAT_EQ(physics.Accumulator(), accumulatorAtPause);

		clock.RequestSteps(1);
		tick(0.5f); // ボタンを押す間隔(実時間)は物理に入らない
		EXPECT_EQ(steps, stepsAtPause + 1u);
		EXPECT_NEAR(physics.Accumulator(), accumulatorAtPause, 1e-6f); // 繰り越し時間はそのまま
		EXPECT_LT(boxY(), yAtPause);

		tick(0.05f);
		EXPECT_EQ(steps, stepsAtPause + 1u); // Step は 1 フレームだけ

		world.Subsystems().EndPlay();
		world.Subsystems().Deinitialize();
	}
}
