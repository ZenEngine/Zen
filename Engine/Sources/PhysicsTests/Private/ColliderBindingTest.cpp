#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <gtest/gtest.h>
#include <filesystem>
#include <ZenTesting/TempDirectory.h>

// Collision.md S3(結線規則 §3-5)のヘッドレス検証:
//  - 衝突は明示 ColliderComponent 派生があるときだけ(StaticMesh 単独は当たらない。D4)
//  - 同エンティティの collider 群は 1 ボディの複合形状(Box + MeshCollider)
//  - queryOnly は別ボディ(Sensor。押し返さない。D12)
//  - MeshCollider は別メッシュを形状ソースに指せる(D5)
namespace zen
{
	namespace
	{
		constexpr float kDt{ 1.0f / 60.0f };

		[[nodiscard]] ResStaticMesh* CreateMeshResource(const RenderMeshData& mesh)
		{
			const zen::test::TempDirectory scratch{ "ZenColliderBindingTest" };
			const std::u8string path{
				(scratch / "ZenColliderBindingTest.znasset").u8string() };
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

		/** 半辺 half の立方体 1 ハル(描画はダミー三角形)。 */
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
					(corner & 1) != 0 ? half : -half, (corner & 2) != 0 ? half : -half, (corner & 4) != 0 ? half : -half });
			}
			return mesh;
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

		Entity* NewEntity(World& world, EntityHandle& outId, const Vector3f& position)
		{
			outId = world.CreateEntity("E");
			Entity* entity{ world.GetEntity(outId) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			return entity;
		}

		EntityHandle SpawnDynamicBox(World& world, const Vector3f& position)
		{
			EntityHandle id{};
			Entity* entity{ NewEntity(world, id, position) };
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

		[[nodiscard]] float BoxRestY(AttachedWorld& attached, const Vector3f& start, int steps = 240)
		{
			const EntityHandle box{ SpawnDynamicBox(attached.world, start) };
			for (int i = 0; i < steps; ++i)
			{
				attached.physics->Step(kDt);
			}
			return attached.world.GetEntity(box)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY();
		}
	}

	TEST(ColliderBindingTest, StaticMeshWithoutColliderDoesNotBind)
	{
		// D4: 暗黙経路なし。凸包データがあっても MeshCollider が無ければ当たらない(箱は床を抜ける)。
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f)) };
		ASSERT_NE(floor, nullptr);
		{
			AttachedWorld attached{};
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			auto* mesh{ new StaticMeshComponent{} };
			mesh->SetMesh(TResourcePtr<ResStaticMesh>{ floor });
			entity->AddComponent(mesh);
			attached.world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(attached.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			EXPECT_EQ(attached.physics->BindingCount(), 0u);
			attached.physics->Step(kDt);
			EXPECT_EQ(attached.physics->BindingCount(), 0u); // pending にも積まれない
			EXPECT_LT(BoxRestY(attached, Vector3f{ 0.0f, 3.0f, 0.0f }), -5.0f);
		}
		floor->Release();
	}

	TEST(ColliderBindingTest, BoxAndMeshColliderFormOneCompoundBody)
	{
		// Box(上面 y=2 の台)+ MeshCollider(床 y=0)を同エンティティに置く → 1 ボディ。両方に当たる。
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f)) };
		ASSERT_NE(floor, nullptr);
		{
			AttachedWorld attached{};
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			auto* mesh{ new StaticMeshComponent{} };
			mesh->SetMesh(TResourcePtr<ResStaticMesh>{ floor });
			entity->AddComponent(mesh);
			entity->AddComponent(new MeshColliderComponent{});
			auto* box{ new BoxColliderComponent{} };
			box->SetHalfExtents(Vector3f{ 1.0f, 2.0f, 1.0f }); // 原点中心 → 上面 y=2
			entity->AddComponent(box);
			attached.world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(attached.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			EXPECT_EQ(attached.physics->Physics().BodyCount(), 1u); // 複合 = ボディ 1 個
			// 台の真上から落とすと台(y=2)に乗り、外から落とすと床(y=0)に乗る。
			EXPECT_NEAR(BoxRestY(attached, Vector3f{ 0.0f, 5.0f, 0.0f }), 2.5f, 0.05f);
			EXPECT_NEAR(BoxRestY(attached, Vector3f{ 5.0f, 5.0f, 0.0f }), 0.5f, 0.05f);
		}
		floor->Release();
	}

	TEST(ColliderBindingTest, QueryOnlyColliderIsSeparateSensorBody)
	{
		// queryOnly の MeshCollider(床)は Sensor の別ボディ = 押し返さない(箱は抜ける)。solid の Box 台は残る。
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f)) };
		ASSERT_NE(floor, nullptr);
		{
			AttachedWorld attached{};
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			auto* mesh{ new StaticMeshComponent{} };
			mesh->SetMesh(TResourcePtr<ResStaticMesh>{ floor });
			entity->AddComponent(mesh);
			auto* meshCollider{ new MeshColliderComponent{} };
			meshCollider->SetQueryOnly(true);
			entity->AddComponent(meshCollider);
			auto* box{ new BoxColliderComponent{} };
			box->SetHalfExtents(Vector3f{ 1.0f, 2.0f, 1.0f });
			entity->AddComponent(box);
			attached.world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(attached.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			EXPECT_EQ(attached.physics->Physics().BodyCount(), 2u); // solid + query
			EXPECT_NEAR(BoxRestY(attached, Vector3f{ 0.0f, 5.0f, 0.0f }), 2.5f, 0.05f); // 台には乗る
			EXPECT_LT(BoxRestY(attached, Vector3f{ 5.0f, 3.0f, 0.0f }), -5.0f);          // 床(query)は抜ける
			// レイは query ボディにも当たる(検出用)。
			PhysicsRayHit hit{};
			EXPECT_TRUE(attached.physics->Physics().CastRay(Vector3f{ 5.0f, 1.0f, 5.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 10.0f, hit));
			EXPECT_NEAR(hit.position.GetY(), 0.0f, 1e-3f);
		}
		floor->Release();
	}

	TEST(ColliderBindingTest, MeshColliderCanUseAnotherMeshAsShapeSource)
	{
		// D5: 描画メッシュ無し(StaticMesh を持たない)エンティティでも、_shapeSource のメッシュで当たる。
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f)) };
		ASSERT_NE(floor, nullptr);
		{
			AttachedWorld attached{};
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			auto* meshCollider{ new MeshColliderComponent{} };
			meshCollider->SetShapeSource(TResourcePtr<ResStaticMesh>{ floor });
			entity->AddComponent(meshCollider);
			attached.world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(attached.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			EXPECT_NEAR(BoxRestY(attached, Vector3f{ 0.0f, 3.0f, 0.0f }), 0.5f, 0.05f);
		}
		// 形状ソースが無い(StaticMesh も _shapeSource も無い)= 結線しない(警告のみ)。
		{
			AttachedWorld attached{};
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			entity->AddComponent(new MeshColliderComponent{});
			attached.world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(attached.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			EXPECT_EQ(attached.physics->BindingCount(), 0u);
		}
		floor->Release();
	}

	TEST(ColliderBindingTest, ExplicitModeOverridesAssetDefault)
	{
		// 既定方針 None のアセット: AssetDefault では当たらず、明示 Simple なら凸包で当たる。
		RenderMeshData data{ MakeCubeHullMesh(1.0f) };
		data.collisionDefault = static_cast<uint32_t>(CollisionDefaultPolicy::None);
		ResStaticMesh* cube{ CreateMeshResource(data) };
		ASSERT_NE(cube, nullptr);
		{
			AttachedWorld attached{};
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			auto* mesh{ new StaticMeshComponent{} };
			mesh->SetMesh(TResourcePtr<ResStaticMesh>{ cube });
			entity->AddComponent(mesh);
			auto* collider{ new MeshColliderComponent{} };
			entity->AddComponent(collider);
			attached.world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(attached.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			EXPECT_EQ(attached.physics->BindingCount(), 0u); // PolicyNone
			collider->SetMode(MeshCollisionMode::Simple); // 変更 → 同期点で Rebind(署名が変わる。ComponentBinding.md §4.4)
			attached.physics->SyncBindings();
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			EXPECT_NEAR(BoxRestY(attached, Vector3f{ 0.0f, 4.0f, 0.0f }), 1.5f, 0.05f); // 半辺 1 の凸包の上
		}
		cube->Release();
	}

	// Play 前の待ち(PlayPathUnificationPlan.md D2 / Collision.md §3-8): MeshCollider の形状ソースが未着の間は結線が pending で
	// IsReady() = false。届いた(参照が解決された)後の同期点で結線され IsReady() = true = 門が開く時点で床がある。
	TEST(ColliderBindingTest, MeshColliderWaitingForItsMeshKeepsAttachmentNotReady)
	{
		ResStaticMesh* floor{ CreateMeshResource(MakeFloorMesh(10.0f)) };
		ASSERT_NE(floor, nullptr);
		{
			AttachedWorld attached{};
			EXPECT_TRUE(attached.physics->IsReady()); // 何も無ければ待つ物も無い
			EntityHandle id{};
			Entity* entity{ NewEntity(attached.world, id, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			auto* mesh{ new StaticMeshComponent{} };
			mesh->SetMesh(TResourcePtr<ResStaticMesh>{ floor->SourceGuid() }); // identity だけ(cooked がまだ来ていない)
			entity->AddComponent(mesh);
			entity->AddComponent(new MeshColliderComponent{});
			attached.world.NotifyEntityReady(id);
			EXPECT_FALSE(attached.physics->IsReady()); // 結線要求が未処理
			attached.physics->SyncBindings();
			EXPECT_EQ(attached.physics->BindingCount(), 0u);
			EXPECT_EQ(attached.physics->PendingBindingCount(), 1u); // メッシュ待ち
			EXPECT_FALSE(attached.physics->IsReady());
			attached.physics->SyncBindings(); // 待ちは解けない(再試行しても未着のまま)
			EXPECT_FALSE(attached.physics->IsReady());

			// cooked が届いて参照が解決された(結線層への変更通知で作り直し要求が積まれる)。
			mesh->SetMesh(TResourcePtr<ResStaticMesh>{ floor });
			attached.physics->SyncBindings();
			EXPECT_TRUE(attached.physics->IsReady());
			EXPECT_EQ(attached.physics->BindingCount(), 1u);
			EXPECT_NEAR(BoxRestY(attached, Vector3f{ 0.0f, 3.0f, 0.0f }), 0.5f, 0.05f); // 床に乗る
		}
		floor->Release();
	}
}
