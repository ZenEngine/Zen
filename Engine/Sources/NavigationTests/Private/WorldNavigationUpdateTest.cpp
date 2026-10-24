#include <ZnNavigationIntegration/NavigationComponents.h>
#include <ZnNavigationIntegration/WorldNavigation.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Tasks/TaskSystem.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <iterator>
#include <vector>

// World のナビの N4(Docs/Design/Navigation.md §6): リンク・エリア・動く障害物の部分更新(別スレッド)・保存と読み込み。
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

		Entity* SpawnEntity(World& world, const Vector3f& position, EntityHandle& outId)
		{
			outId = world.CreateEntity("E");
			Entity* entity{ world.GetEntity(outId) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			return entity;
		}

		EntityHandle SpawnBox(World& world, const Vector3f& position, const Vector3f& halfExtents)
		{
			EntityHandle id{};
			Entity* entity{ SpawnEntity(world, position, id) };
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			entity->AddComponent(collider);
			world.NotifyEntityReady(id);
			return id;
		}

		void MoveEntity(World& world, const EntityHandle id, const Vector3f& position)
		{
			world.GetEntity(id)->FindComponentByType<TransformComponent>()->SetLocalTransform(position, Quaternion::Identity,
				Vector3f{ 1.0f, 1.0f, 1.0f });
		}
	}

	/** NavLink: 溝で分かれた 2 つの床を、リンクのコンポーネントでつなぐ。 */
	TEST(WorldNavigationUpdate, LinkComponentConnectsIslands)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ -6.0f, -0.1f, 0.0f }, Vector3f{ 4.0f, 0.1f, 4.0f });
		SpawnBox(world, Vector3f{ 6.0f, -0.1f, 0.0f }, Vector3f{ 4.0f, 0.1f, 4.0f });
		EntityHandle linkId{};
		Entity* linkEntity{ SpawnEntity(world, Vector3f{ -3.0f, 0.0f, 0.0f }, linkId) };
		auto* link{ new NavLinkComponent{} };
		link->SetEndOffset(Vector3f{ 6.0f, 0.0f, 0.0f }); // (−3,0,0) → (3,0,0)
		linkEntity->AddComponent(link);
		world.NotifyEntityReady(linkId);

		ASSERT_TRUE(attached.navigation->Rebuild());
		EXPECT_EQ(attached.navigation->GetLastStats().links, 1u);
		EXPECT_EQ(attached.navigation->FindPath(Vector3f{ -6.0f, 0.0f, 0.0f }, Vector3f{ 6.0f, 0.0f, 0.0f }).status, nav::NavQueryStatus::Success);
	}

	/** NavModifier の area で塗った帯は、その種類のコストが高ければ避ける(コスト 1 の種類は真っすぐ通る)。 */
	TEST(WorldNavigationUpdate, ModifierAreaAndAgentCostSteerPaths)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		// 帯: 床の上に薄い板(上面 0.02 m)。x = −1〜+1、z = −10〜+6。エリア 5 で塗る。
		const EntityHandle mud{ SpawnBox(world, Vector3f{ 0.0f, 0.01f, -2.0f }, Vector3f{ 1.0f, 0.01f, 8.0f }) };
		auto* modifier{ new NavModifierComponent{} };
		modifier->SetIgnoreFromBuild(false);
		modifier->SetArea(5);
		world.GetEntity(mud)->AddComponent(modifier);

		NavAgentType walker{};
		walker.name = u8"Walker";
		NavAgentType cautious{};
		cautious.name = u8"Cautious";
		cautious.areaCosts[5] = 100.0f;
		const NavAgentType types[2]{ walker, cautious };
		attached.navigation->SetAgentTypes(types);
		ASSERT_TRUE(attached.navigation->Rebuild());
		EXPECT_EQ(attached.navigation->GetLastStats().areaModifiers, 1u);

		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		const nav::NavPath direct{ attached.navigation->FindPath(start, end, 0) };
		const nav::NavPath around{ attached.navigation->FindPath(start, end, 1) };
		ASSERT_EQ(direct.status, nav::NavQueryStatus::Success);
		ASSERT_EQ(around.status, nav::NavQueryStatus::Success);
		EXPECT_LT(direct.Length(), 11.0f) << "コスト 1 の種類は帯を横切る";
		EXPECT_GT(around.Length(), 20.0f) << "コスト 100 の種類は帯の切れ目まで回り込む";
	}

	/**
	* 動く障害物: 隙間に置いた障害物で通れない → 動かすと(Update が前後の位置にかかるタイルだけを別スレッドで作り直し)通れる。
	* TaskSystem 付き(本番と同じ別スレッド)で確かめる。
	*/
	TEST(WorldNavigationUpdate, MovingObstacleRebuildsAffectedTilesOnWorkers)
	{
		TaskSystem tasks{};
		NavigationWorld attached{};
		attached.navigation->SetTaskSystem(&tasks);
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f }); // z = −10〜+6、隙間 z = +6〜+10
		EntityHandle doorId{};
		Entity* door{ SpawnEntity(world, Vector3f{ 0.0f, 1.0f, 8.0f }, doorId) };
		auto* obstacle{ new NavObstacleComponent{} };
		obstacle->SetHalfExtents(Vector3f{ 0.5f, 1.0f, 2.0f }); // 隙間を塞ぐ
		door->AddComponent(obstacle);
		world.NotifyEntityReady(doorId);

		ASSERT_TRUE(attached.navigation->Rebuild());
		EXPECT_EQ(attached.navigation->GetLastStats().obstacles, 1u);
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial) << "前提: 障害物が隙間を塞ぐ";

		// 動かさなければ作り直さない。
		attached.navigation->Update();
		EXPECT_FALSE(attached.navigation->HasPendingRebuild());

		MoveEntity(world, doorId, Vector3f{ 8.0f, 1.0f, 8.0f }); // 隙間からどける
		attached.navigation->Update(); // 動いたのを見て、別スレッドで作り直しを始める
		attached.navigation->FlushPendingRebuilds();
		EXPECT_FALSE(attached.navigation->HasPendingRebuild());
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Success) << "どけた後は隙間を通れる";

		MoveEntity(world, doorId, Vector3f{ 0.0f, 1.0f, 8.0f }); // 戻す
		attached.navigation->Update();
		attached.navigation->FlushPendingRebuilds();
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial) << "戻すとまた塞がる";
	}

	/** 部分更新の結果は、全体を作り直した結果とバイト一致する(保存した中身で比べる)。 */
	TEST(WorldNavigationUpdate, PartialRebuildMatchesFullRebuild)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string partialPath{ (directory / "partial.nav").u8string() };
		const std::u8string fullPath{ (directory / "full.nav").u8string() };

		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 30.0f, 0.1f, 30.0f });
		EntityHandle rockId{};
		Entity* rock{ SpawnEntity(world, Vector3f{ 5.0f, 1.0f, 5.0f }, rockId) };
		rock->AddComponent(new NavObstacleComponent{});
		world.NotifyEntityReady(rockId);
		ASSERT_TRUE(attached.navigation->Rebuild());

		MoveEntity(world, rockId, Vector3f{ -12.0f, 1.0f, 3.0f });
		attached.navigation->Update();
		attached.navigation->FlushPendingRebuilds();
		ASSERT_TRUE(attached.navigation->SaveToFile(StringView{ partialPath.c_str() }));

		ASSERT_TRUE(attached.navigation->Rebuild());
		ASSERT_TRUE(attached.navigation->SaveToFile(StringView{ fullPath.c_str() }));
		EXPECT_EQ(std::filesystem::file_size(partialPath), std::filesystem::file_size(fullPath));
		std::ifstream a{ std::filesystem::path{ partialPath }, std::ios::binary };
		std::ifstream b{ std::filesystem::path{ fullPath }, std::ios::binary };
		EXPECT_TRUE(std::equal(std::istreambuf_iterator<char>{ a }, std::istreambuf_iterator<char>{}, std::istreambuf_iterator<char>{ b }))
			<< "部分更新 = 全体の作り直し";
	}

	/** 保存 → 別の World へ読み込むと、作り直さずに同じ経路が引ける(焼き込みの読み込み)。 */
	TEST(WorldNavigationUpdate, SavedNavMeshLoadsIntoAnotherWorld)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string path{ (directory / "baked.nav").u8string() };
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		float bakedLength{ 0.0f };
		{
			NavigationWorld source{};
			SpawnBox(source.world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
			SpawnBox(source.world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
			ASSERT_TRUE(source.navigation->Rebuild());
			bakedLength = source.navigation->FindPath(start, end).Length();
			ASSERT_TRUE(source.navigation->SaveToFile(StringView{ path.c_str() }));
		}
		NavigationWorld target{}; // 形の無い World
		EXPECT_FALSE(target.navigation->HasNavMesh());
		ASSERT_TRUE(target.navigation->LoadFromFile(StringView{ path.c_str() }));
		ASSERT_TRUE(target.navigation->HasNavMesh());
		const nav::NavPath path2{ target.navigation->FindPath(start, end) };
		ASSERT_EQ(path2.status, nav::NavQueryStatus::Success);
		EXPECT_FLOAT_EQ(path2.Length(), bakedLength);

		const std::u8string missing{ (directory / "no-such-file.nav").u8string() };
		std::filesystem::remove(directory / "no-such-file.nav");
		EXPECT_FALSE(target.navigation->LoadFromFile(StringView{ missing.c_str() }));
	}

	/** 小刻みに動く障害物: 1 回の移動は閾値(5 cm)未満でも、累積で動いたら作り直す(基準は最後に作り直した位置)。 */
	TEST(WorldNavigationUpdate, SmallObstacleStepsAccumulate)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
		EntityHandle doorId{};
		Entity* door{ SpawnEntity(world, Vector3f{ 0.0f, 1.0f, 8.0f }, doorId) };
		auto* obstacle{ new NavObstacleComponent{} };
		obstacle->SetHalfExtents(Vector3f{ 0.5f, 1.0f, 2.0f });
		door->AddComponent(obstacle);
		world.NotifyEntityReady(doorId);
		ASSERT_TRUE(attached.navigation->Rebuild());
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		ASSERT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial);

		// 2 cm ずつ 400 回(合計 8 m)どける。毎回の移動は閾値未満。
		for (int32_t step{ 1 }; step <= 400; ++step)
		{
			MoveEntity(world, doorId, Vector3f{ 0.02f * static_cast<float>(step), 1.0f, 8.0f });
			attached.navigation->Update();
		}
		attached.navigation->FlushPendingRebuilds();
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Success) << "累積の移動で作り直されていない";
	}

	/**
	* 同じ Entity に NavObstacleComponent が 2 個: 形(CollectWorldNavGeometry)も追跡(TrackObstacles)も Entity 単位で、
	* その Entity の最初の個体だけを見る(WorldTypeIndex.md §4.5 / §7-15)。形の障害物は 1 件・追跡する箱は 1 件で、その箱は
	* 最初の個体の大きさ。TrackObstacles の `obstacle != owner->FindComponentByType<NavObstacleComponent>()` のガードを消すと、
	* 2 個目(小さい箱)が同じ Entity キーの箱を上書きし、TryGetTrackedObstacleBox の箱が小さくなって落ちる。
	*/
	TEST(WorldNavigationUpdate, TwoObstaclesOnOneEntityTrackOneBox)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		SpawnBox(world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f }); // 隙間 z = +6〜+10
		EntityHandle doorId{};
		Entity* door{ SpawnEntity(world, Vector3f{ 0.0f, 1.0f, 8.0f }, doorId) };
		auto* first{ new NavObstacleComponent{} };
		first->SetHalfExtents(Vector3f{ 0.5f, 1.0f, 2.0f }); // 隙間を塞ぐ
		door->AddComponent(first);
		auto* second{ new NavObstacleComponent{} };
		second->SetHalfExtents(Vector3f{ 0.05f, 0.05f, 0.05f }); // 2 個目 = 無視される(小さい)
		door->AddComponent(second);
		world.NotifyEntityReady(doorId);
		ASSERT_EQ(world.ComponentCountOf<NavObstacleComponent>(), 2u);

		ASSERT_TRUE(attached.navigation->Rebuild());
		EXPECT_EQ(attached.navigation->GetLastStats().obstacles, 1u) << "形に入る障害物は Entity ごとに 1 件";
		EXPECT_EQ(attached.navigation->TrackedObstacleCount(), 1u) << "追跡する箱も Entity ごとに 1 件";
		nav::NavBounds tracked{};
		ASSERT_TRUE(attached.navigation->TryGetTrackedObstacleBox(doorId, tracked));
		// 最初の個体の箱 = 位置 (0,1,8) ± (0.5,1,2)(回転なし・等倍)。2 個目なら ± 0.05 になる。
		EXPECT_NEAR(tracked.min.GetX(), -0.5f, 1.0e-4f);
		EXPECT_NEAR(tracked.max.GetX(), 0.5f, 1.0e-4f);
		EXPECT_NEAR(tracked.min.GetZ(), 6.0f, 1.0e-4f);
		EXPECT_NEAR(tracked.max.GetZ(), 10.0f, 1.0e-4f);
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		ASSERT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial) << "最初の個体(大きい箱)が隙間を塞ぐ";

		// どけると作り直され、隙間を通れる(追跡の箱も最初の個体のまま動く)。
		attached.navigation->Update();
		EXPECT_FALSE(attached.navigation->HasPendingRebuild());
		MoveEntity(world, doorId, Vector3f{ 8.0f, 1.0f, 8.0f });
		attached.navigation->Update();
		attached.navigation->FlushPendingRebuilds();
		EXPECT_EQ(attached.navigation->TrackedObstacleCount(), 1u);
		ASSERT_TRUE(attached.navigation->TryGetTrackedObstacleBox(doorId, tracked));
		EXPECT_NEAR(tracked.min.GetX(), 7.5f, 1.0e-4f);
		EXPECT_NEAR(tracked.max.GetX(), 8.5f, 1.0e-4f);
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Success);
	}

	/** 構築の設定が違う同名の種類へは読み込まない(半径 0.3 m で焼いたナビを半径 1.5 m の種類で使わない)。 */
	TEST(WorldNavigationUpdate, LoadRejectsDifferentAgentSettings)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string path{ (directory / "settings.nav").u8string() };
		{
			NavigationWorld source{};
			SpawnBox(source.world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
			ASSERT_TRUE(source.navigation->Rebuild());
			ASSERT_TRUE(source.navigation->SaveToFile(StringView{ path.c_str() }));
		}
		NavigationWorld target{};
		NavAgentType large{};
		large.name = u8"Default";
		large.settings.agent.radius = 1.5f;
		target.navigation->SetAgentTypes({ &large, 1 });
		EXPECT_FALSE(target.navigation->LoadFromFile(StringView{ path.c_str() }));
		EXPECT_FALSE(target.navigation->HasNavMesh()) << "設定が違うナビを採用した";

		NavigationWorld renamed{};
		NavAgentType other{};
		other.name = u8"Other";
		renamed.navigation->SetAgentTypes({ &other, 1 });
		EXPECT_FALSE(renamed.navigation->LoadFromFile(StringView{ path.c_str() })) << "必要な種類がファイルに無いのに成功した";
	}

	/**
	* 焼いたナビを読んだ後は、今の障害物を反映し、保存したときの障害物の古い穴は消す。
	* (障害物なしで焼く → 障害物で隙間を塞いだ World へ読む = 通れない / 隙間を塞いで焼く → 障害物の無い World へ読む = 通れる)
	*/
	TEST(WorldNavigationUpdate, LoadAppliesCurrentObstaclesAndClearsStaleOnes)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string openPath{ (directory / "open.nav").u8string() };
		const std::u8string blockedPath{ (directory / "blocked.nav").u8string() };
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		const auto buildLevel = [](World& world, const bool withDoor)
		{
			SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
			SpawnBox(world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
			if (withDoor)
			{
				EntityHandle doorId{};
				Entity* door{ SpawnEntity(world, Vector3f{ 0.0f, 1.0f, 8.0f }, doorId) };
				auto* obstacle{ new NavObstacleComponent{} };
				obstacle->SetHalfExtents(Vector3f{ 0.5f, 1.0f, 2.0f });
				door->AddComponent(obstacle);
				world.NotifyEntityReady(doorId);
			}
		};
		{
			NavigationWorld open{};
			buildLevel(open.world, false);
			ASSERT_TRUE(open.navigation->Rebuild());
			ASSERT_TRUE(open.navigation->SaveToFile(StringView{ openPath.c_str() }));
			NavigationWorld blocked{};
			buildLevel(blocked.world, true);
			ASSERT_TRUE(blocked.navigation->Rebuild());
			ASSERT_TRUE(blocked.navigation->SaveToFile(StringView{ blockedPath.c_str() }));
		}
		{
			NavigationWorld withDoor{};
			buildLevel(withDoor.world, true);
			ASSERT_TRUE(withDoor.navigation->LoadFromFile(StringView{ openPath.c_str() }));
			withDoor.navigation->FlushPendingRebuilds();
			EXPECT_EQ(withDoor.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial) << "今の障害物が反映されていない";
		}
		{
			NavigationWorld withoutDoor{};
			buildLevel(withoutDoor.world, false);
			ASSERT_TRUE(withoutDoor.navigation->LoadFromFile(StringView{ blockedPath.c_str() }));
			withoutDoor.navigation->FlushPendingRebuilds();
			EXPECT_EQ(withoutDoor.navigation->FindPath(start, end).status, nav::NavQueryStatus::Success) << "保存したときの障害物の穴が残っている";
		}
	}

	/**
	* 読んだ直後(障害物の作り直しが残っている間)は保存を拒否する。保存を許すと、古い穴の位置(保存したときの障害物の箱)を
	* 失ったまま穴の残ったナビを書いてしまう。作り直しを済ませれば保存でき、それを読むと穴は無い。
	*/
	TEST(WorldNavigationUpdate, SaveRefusedUntilRebuildsAfterLoadFinish)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string blockedPath{ (directory / "blocked-resave.nav").u8string() };
		const std::u8string resavedPath{ (directory / "resaved.nav").u8string() };
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		const auto buildWalls = [](World& world)
		{
			SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
			SpawnBox(world, Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
		};
		{
			NavigationWorld blocked{};
			buildWalls(blocked.world);
			EntityHandle doorId{};
			Entity* door{ SpawnEntity(blocked.world, Vector3f{ 0.0f, 1.0f, 8.0f }, doorId) };
			auto* obstacle{ new NavObstacleComponent{} };
			obstacle->SetHalfExtents(Vector3f{ 0.5f, 1.0f, 2.0f });
			door->AddComponent(obstacle);
			blocked.world.NotifyEntityReady(doorId);
			ASSERT_TRUE(blocked.navigation->Rebuild());
			ASSERT_TRUE(blocked.navigation->SaveToFile(StringView{ blockedPath.c_str() }));
		}
		{
			NavigationWorld open{}; // 障害物の無い World
			buildWalls(open.world);
			ASSERT_TRUE(open.navigation->LoadFromFile(StringView{ blockedPath.c_str() }));
			ASSERT_TRUE(open.navigation->HasPendingRebuild());
			EXPECT_FALSE(open.navigation->SaveToFile(StringView{ resavedPath.c_str() })) << "作り直しが残っているのに保存した";
			open.navigation->FlushPendingRebuilds();
			ASSERT_TRUE(open.navigation->SaveToFile(StringView{ resavedPath.c_str() }));
		}
		NavigationWorld empty{}; // 形も障害物も無い World へ読む(作り直しが起きない = ファイルの中身そのもの)
		ASSERT_TRUE(empty.navigation->LoadFromFile(StringView{ resavedPath.c_str() }));
		EXPECT_FALSE(empty.navigation->HasPendingRebuild());
		EXPECT_EQ(empty.navigation->FindPath(start, end).status, nav::NavQueryStatus::Success) << "保存したナビに古い穴が残っている";
	}

	/**
	* 形が揃っていないときの部分更新は、どのタイルも差し替えない(「形が無い」と「まだ読めない」を分ける)。
	* (1) 壁が未ロードで床だけ読める = 床だけで作ったタイル(壁を素通りできる)を当てない。(2) 形が 1 つも無い World = 焼いたタイルを消さない。
	* どちらも失敗として箱を残す。形が揃ってから頼み直すと差し替わる。
	*/
	TEST(WorldNavigationUpdate, IncompleteGeometryDoesNotReplaceTiles)
	{
		NavigationWorld attached{};
		World& world{ attached.world };
		SpawnBox(world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
		const EntityHandle wall{ SpawnBox(world, Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.2f, 1.0f, 10.0f }) }; // 床を 2 つに分ける
		ASSERT_TRUE(attached.navigation->Rebuild());
		const Vector3f start{ -5.0f, 0.0f, 0.0f };
		const Vector3f end{ 5.0f, 0.0f, 0.0f };
		ASSERT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial) << "前提: 壁で通れない";
		const nav::NavBounds area{ Vector3f{ -10.0f, -1.0f, -10.0f }, Vector3f{ 10.0f, 2.0f, 10.0f } };

		// 壁の形が「読めない」状態: 壁を集める形から外し(遠くへ)、未ロードの地形を置く(未ロードの数 > 0)。床は読める。
		MoveEntity(world, wall, Vector3f{ 1000.0f, 1.0f, 0.0f });
		EntityHandle terrainId{};
		Entity* terrain{ SpawnEntity(world, Vector3f{ 0.0f, 0.0f, 0.0f }, terrainId) };
		terrain->AddComponent(new TerrainComponent{}); // 資産が無い = 未ロード
		world.NotifyEntityReady(terrainId);
		attached.navigation->RequestRebuild(area);
		attached.navigation->FlushPendingRebuilds();
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Partial) << "壁の欠けた形で作ったタイルを当てた";
		EXPECT_TRUE(attached.navigation->HasFailedRebuild()) << "差し替えなかった箱を失敗として残していない";

		// 未ロードが無くなれば(壁は遠くへ動いたまま)、頼み直しで差し替わる = 通れる。
		Entity* terrainEntity{ world.GetEntity(terrainId) };
		terrainEntity->DestroyComponentImmediate(terrainEntity->FindComponentByType<TerrainComponent>()->GetComponentHandle());
		attached.navigation->RequestRebuild(area);
		attached.navigation->FlushPendingRebuilds();
		EXPECT_EQ(attached.navigation->FindPath(start, end).status, nav::NavQueryStatus::Success) << "形が揃ったのに差し替わらない";
	}

	/** 障害物の箱を含む焼いたナビを、形がまだ 1 つも無い World へ読んでも、障害物の作り直しで焼いたタイルを消さない。 */
	TEST(WorldNavigationUpdate, LoadIntoEmptyWorldKeepsBakedTiles)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string path{ (directory / "blocked-empty.nav").u8string() };
		{
			NavigationWorld source{};
			SpawnBox(source.world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 10.0f, 0.1f, 10.0f });
			EntityHandle rockId{};
			Entity* rock{ SpawnEntity(source.world, Vector3f{ 5.0f, 1.0f, 5.0f }, rockId) };
			rock->AddComponent(new NavObstacleComponent{});
			source.world.NotifyEntityReady(rockId);
			ASSERT_TRUE(source.navigation->Rebuild());
			ASSERT_TRUE(source.navigation->SaveToFile(StringView{ path.c_str() }));
		}
		NavigationWorld empty{};
		ASSERT_TRUE(empty.navigation->LoadFromFile(StringView{ path.c_str() }));
		const uint32_t tiles{ empty.navigation->GetNavMesh().GetTileCount() };
		ASSERT_GT(tiles, 0u);
		ASSERT_TRUE(empty.navigation->HasPendingRebuild()) << "前提: 保存したときの障害物の箱を作り直す";
		empty.navigation->FlushPendingRebuilds();
		EXPECT_EQ(empty.navigation->GetNavMesh().GetTileCount(), tiles) << "形の無い World の作り直しで焼いたタイルを消した";
		EXPECT_TRUE(empty.navigation->HasFailedRebuild());
		EXPECT_EQ(empty.navigation->FindPath(Vector3f{ -5.0f, 0.0f, -5.0f }, Vector3f{ -5.0f, 0.0f, 5.0f }).status, nav::NavQueryStatus::Success);
	}

	/** 読み込み: 2 つ目の種類のナビ本体が壊れていたら、1 つ目も含めて何も変えない(途中まで採用しない)。 */
	TEST(WorldNavigationUpdate, LoadWithCorruptSecondAgentChangesNothing)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / "ZenNavigationTests" };
		std::filesystem::create_directories(directory);
		const std::u8string path{ (directory / "corrupt-second.nav").u8string() };
		NavAgentType walker{};
		walker.name = u8"Walker";
		NavAgentType large{};
		large.name = u8"Large";
		large.settings.agent.radius = 1.0f;
		const NavAgentType types[2]{ walker, large };
		{
			NavigationWorld source{};
			source.navigation->SetAgentTypes(types);
			SpawnBox(source.world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 30.0f, 0.1f, 30.0f }); // 広い床
			ASSERT_TRUE(source.navigation->Rebuild());
			ASSERT_TRUE(source.navigation->SaveToFile(StringView{ path.c_str() }));
		}
		// 2 つ目の種類の NavMeshData の先頭(マジック)を壊す。形式: 'ZNNB'・版・数・種類ごとに(名前長・名前・設定長・設定・データ長・データ)。
		std::vector<uint8_t> bytes{};
		{
			std::ifstream in{ std::filesystem::path{ path }, std::ios::binary };
			bytes.assign(std::istreambuf_iterator<char>{ in }, std::istreambuf_iterator<char>{});
		}
		const auto readU32 = [&](size_t& offset)
		{
			uint32_t value{ 0 };
			std::memcpy(&value, bytes.data() + offset, sizeof(value));
			offset += sizeof(value);
			return value;
		};
		size_t offset{ 12 };
		size_t secondData{ 0 };
		for (uint32_t agent{ 0 }; agent < 2; ++agent)
		{
			offset += readU32(offset); // 名前
			offset += readU32(offset); // 設定
			const uint32_t dataLength{ readU32(offset) };
			ASSERT_GT(dataLength, 4u);
			secondData = offset;
			offset += dataLength;
		}
		bytes[secondData] ^= 0xFF;
		{
			std::ofstream out{ std::filesystem::path{ path }, std::ios::binary | std::ios::trunc };
			out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		}

		NavigationWorld target{};
		target.navigation->SetAgentTypes(types);
		SpawnBox(target.world, Vector3f{ 0.0f, -0.1f, 0.0f }, Vector3f{ 5.0f, 0.1f, 5.0f }); // 狭い床(焼いたナビと違う)
		ASSERT_TRUE(target.navigation->Rebuild());
		const Vector3f far{ 20.0f, 0.0f, 20.0f };
		Vector3f nearest{};
		ASSERT_FALSE(target.navigation->FindNearestPoint(far, nearest, 0)) << "前提: 狭い床では届かない";
		EXPECT_FALSE(target.navigation->LoadFromFile(StringView{ path.c_str() }));
		EXPECT_FALSE(target.navigation->FindNearestPoint(far, nearest, 0))
			<< "壊れた 2 つ目の前に 1 つ目の種類だけ採用した";
		EXPECT_TRUE(target.navigation->HasNavMesh(0) && target.navigation->HasNavMesh(1)) << "失敗した読み込みで元のナビを捨てた";
	}
}
