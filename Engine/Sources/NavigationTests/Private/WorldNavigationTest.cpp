#include <ZnNavigationIntegration/WorldNavigation.h>
#include <ZnNavigationIntegration/NavigationComponents.h>
#include <ZnNavigation/NavGeometry.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>

#include <gtest/gtest.h>

// World の衝突形状からナビメッシュを作る(Docs/Design/Navigation.md N2)。
namespace zen::test
{
	namespace
	{
		struct NavigationWorld final
		{
			World world{};
			WorldNavigation* navigation{ nullptr };
			NavigationWorld()
			{
				world.Subsystems().Register<WorldNavigation>(nullptr);
				(void)world.Subsystems().Initialize();
				navigation = &world.Subsystems().GetRequired<WorldNavigation>();
			}
			~NavigationWorld() { world.Subsystems().Deinitialize(); }
		};

		/** 箱のコライダーを持つエンティティ。motion = Static なら RigidBody を付けない(コライダーだけ = Static)。 */
		EntityHandle SpawnBox(World& world, const Vector3f& position, const Vector3f& halfExtents,
			const PhysicsBodyMotion motion = PhysicsBodyMotion::Static, const bool queryOnly = false,
			const Quaternion& rotation = Quaternion::Identity)
		{
			const EntityHandle id{ world.CreateEntity("Box") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, rotation, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			collider->SetQueryOnly(queryOnly);
			entity->AddComponent(collider);
			if (motion != PhysicsBodyMotion::Static)
			{
				auto* body{ new RigidBodyComponent{} };
				body->SetMotionType(motion);
				entity->AddComponent(body);
			}
			world.NotifyEntityReady(id);
			return id;
		}
	}

	namespace
	{
		/** 範囲のコンポーネントだけを持つエンティティ。 */
		void SpawnBounds(World& world, const Vector3f& center, const Vector3f& halfExtents)
		{
			const EntityHandle id{ world.CreateEntity("Bounds") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(center, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* bounds{ new NavMeshBoundsComponent{} };
			bounds->SetHalfExtents(halfExtents);
			entity->AddComponent(bounds);
			world.NotifyEntityReady(id);
		}
	}

	/** Static の床と壁から作ったナビで、壁の隙間を回り込む経路が引ける。動くもの・クエリ専用は形に入らない。 */
	TEST(WorldNavigation, BuildsFromStaticCollidersAndRoutesAroundWalls)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });          // 床(上面 y = 0)
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });            // 壁(z = +6〜+10 が隙間)
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, 8.0f }, Vector3f{ 0.2f, 1.0f, 2.0f }, PhysicsBodyMotion::Dynamic); // 隙間の中の動く箱
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, 8.0f }, Vector3f{ 0.2f, 1.0f, 2.0f }, PhysicsBodyMotion::Static, /*queryOnly*/ true); // クエリ専用

		ASSERT_TRUE(attached.navigation->Rebuild()) << reinterpret_cast<const char*>(attached.navigation->GetLastResult().error.c_str());
		ASSERT_TRUE(attached.navigation->HasNavMesh());
		const NavGeometryStats& stats{ attached.navigation->GetLastStats() };
		EXPECT_EQ(stats.primitiveColliders, 2u) << "床と壁";
		EXPECT_EQ(stats.skippedDynamic, 1u);
		EXPECT_EQ(stats.skippedQueryOnly, 1u);

		// 動く箱・クエリ専用の箱は隙間を塞がない = 隙間を通る経路が引ける。
		const nav::NavPath path{ attached.navigation->FindPath(Vector3f{ -5.0f, 0.0f, -5.0f }, Vector3f{ 5.0f, 0.0f, -5.0f }) };
		ASSERT_EQ(path.status, nav::NavQueryStatus::Success);
		EXPECT_GT(path.Length(), 20.0f) << "隙間(z > 6)まで回り込む";
	}

	/** エンティティの回転が形に掛かる: Y 軸 90° 回した壁は x 方向に伸び、z を横切る経路を塞ぐ。 */
	TEST(WorldNavigation, AppliesEntityRotationToColliders)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		// 局所の z 方向に長い壁(半分 8 m)を Y 軸 90° 回す → x = −10〜+6 を塞ぐ壁(z = 0 付近)。
		const float s{ 0.70710678f };
		SpawnBox(world, Vector3f{ -2.0f, 1.0f, 0.0f }, Vector3f{ 0.2f, 1.0f, 8.0f }, PhysicsBodyMotion::Static, false,
			Quaternion{ 0.0f, s, 0.0f, s });
		ASSERT_TRUE(attached.navigation->Rebuild());

		const nav::NavPath path{ attached.navigation->FindPath(Vector3f{ -5.0f, 0.0f, -5.0f }, Vector3f{ -5.0f, 0.0f, 5.0f }) };
		ASSERT_EQ(path.status, nav::NavQueryStatus::Success);
		EXPECT_GT(path.Length(), 20.0f) << "回した壁(x = −10〜+6)の端まで回り込む";
	}

	/** 形が無い World では作れず、理由が付く(既存のナビメッシュは捨てる)。 */
	TEST(WorldNavigation, EmptyWorldFailsWithReason)
	{
		NavigationWorld attached{};
		EXPECT_FALSE(attached.navigation->Rebuild());
		EXPECT_FALSE(attached.navigation->GetLastResult().error.IsEmpty());
		EXPECT_FALSE(attached.navigation->HasNavMesh());
		EXPECT_EQ(attached.navigation->FindPath(Vector3f{ 0.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }).status, nav::NavQueryStatus::Failed);
	}

	/** NavMeshBounds があれば、ナビはその箱の中だけ(箱の外の床へは行けない)。 */
	TEST(WorldNavigation, BoundsComponentLimitsTheBuild)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 60.0f, 0.1f, 60.0f });
		SpawnBounds(world, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 10.0f, 5.0f, 10.0f });
		ASSERT_TRUE(attached.navigation->Rebuild()) << reinterpret_cast<const char*>(attached.navigation->GetLastResult().error.c_str());
		EXPECT_EQ(attached.navigation->GetLastStats().boundsVolumes, 1u);

		Vector3f nearest{};
		EXPECT_FALSE(attached.navigation->FindNearestPoint(Vector3f{ 40.0f, 0.0f, 40.0f }, nearest)) << "箱の外にナビは無い";
		EXPECT_TRUE(attached.navigation->FindNearestPoint(Vector3f{ 5.0f, 0.0f, 5.0f }, nearest));
	}

	/** NavModifier(ignoreFromBuild)の付いた壁はナビの形に入らない = 回り込まずに真っすぐ通れる。 */
	TEST(WorldNavigation, ModifierExcludesEntityFromTheBuild)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		const EntityHandle wall{ SpawnBox(world, Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.2f, 1.0f, 10.0f }) }; // 床を完全に仕切る壁
		world.GetEntity(wall)->AddComponent(new NavModifierComponent{});
		ASSERT_TRUE(attached.navigation->Rebuild());
		EXPECT_EQ(attached.navigation->GetLastStats().skippedByModifier, 1u);

		const Vector3f start{ -5.0f, 0.0f, 0.0f };
		const Vector3f end{ 5.0f, 0.0f, 0.0f };
		const nav::NavPath path{ attached.navigation->FindPath(start, end) };
		ASSERT_EQ(path.status, nav::NavQueryStatus::Success);
		EXPECT_NEAR(path.Length(), 10.0f, 0.1f) << "壁は無いものとして真っすぐ";
	}

	/**
	* 形を持たない Entity(NavModifier だけ・コライダー無し)も候補に入り、IgnoreFromBuild は skippedByModifier に数える
	* (= 全 Entity 走査だった頃と同じ意味「Modifier で外した Entity の数」。WorldTypeIndex.md §6)。形は無いので出力は変わらない。
	* CollectWorldNavGeometry の候補から AppendOwners<NavModifierComponent> を消すと 1 → 0 になり落ちる。
	*/
	TEST(WorldNavigation, ModifierOnlyEntityIsCountedAsSkipped)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		const EntityHandle marker{ world.CreateEntity("Marker") };
		Entity* entity{ world.GetEntity(marker) };
		auto* transform{ new TransformComponent{} };
		transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		entity->AddComponent(transform);
		entity->AddComponent(new NavModifierComponent{}); // 既定 = IgnoreFromBuild
		world.NotifyEntityReady(marker);
		ASSERT_TRUE(attached.navigation->Rebuild()) << reinterpret_cast<const char*>(attached.navigation->GetLastResult().error.c_str());
		const NavGeometryStats& stats{ attached.navigation->GetLastStats() };
		EXPECT_EQ(stats.skippedByModifier, 1u);
		EXPECT_EQ(stats.primitiveColliders, 1u) << "床だけ(Modifier だけの Entity は形を積まない)";

		const nav::NavPath path{ attached.navigation->FindPath(Vector3f{ -5.0f, 0.0f, 0.0f }, Vector3f{ 5.0f, 0.0f, 0.0f }) };
		ASSERT_EQ(path.status, nav::NavQueryStatus::Success);
		EXPECT_NEAR(path.Length(), 10.0f, 0.1f);
	}

	/** 歩く人の種類ごとに別のナビ: 幅 2 m の隙間は、半径 0.3 m の人は通れ、半径 1.5 m の人は通れない。 */
	TEST(WorldNavigation, AgentTypesBuildSeparateNavMeshes)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 12.0f, 0.1f, 12.0f });
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, -3.0f }, Vector3f{ 0.2f, 1.0f, 9.0f }); // z = −12〜+6
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, 10.0f }, Vector3f{ 0.2f, 1.0f, 2.0f }); // z = +8〜+12(隙間 z = 6〜8)

		NavAgentType small{};
		small.name = u8"Small";
		NavAgentType large{};
		large.name = u8"Large";
		large.settings.agent.radius = 1.5f;
		const NavAgentType types[2]{ small, large };
		attached.navigation->SetAgentTypes(types);
		ASSERT_EQ(attached.navigation->GetAgentTypeCount(), 2u);
		uint32_t largeIndex{ 99 };
		ASSERT_TRUE(attached.navigation->FindAgentType(StringView{ u8"Large" }, largeIndex));
		EXPECT_EQ(largeIndex, 1u);
		ASSERT_TRUE(attached.navigation->Rebuild());

		const Vector3f start{ -6.0f, 0.0f, 0.0f };
		const Vector3f end{ 6.0f, 0.0f, 0.0f };
		EXPECT_EQ(attached.navigation->FindPath(start, end, 0).status, nav::NavQueryStatus::Success) << "小さい人は隙間を通れる";
		EXPECT_EQ(attached.navigation->FindPath(start, end, largeIndex).status, nav::NavQueryStatus::Partial) << "大きい人は通れない";
		EXPECT_EQ(attached.navigation->FindPath(start, end, 7).status, nav::NavQueryStatus::Failed) << "無い種類";
	}
}
