#include <ZnNavigation/NavGeometry.h>
#include <ZnNavigation/NavMesh.h>
#include <ZnNavigation/NavMeshBuilder.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>

// Navigation モジュール N4(Docs/Design/Navigation.md): タイル単位の作り直し・リンク・エリアのコスト・障害物の箱・保存。
namespace zen::test
{
	using namespace zen::nav;

	namespace
	{
		void AddFloor(NavGeometry& geometry, const float centerX, const float centerZ, const float halfX, const float halfZ, const float top = 0.0f)
		{
			geometry.AddBox(Vector3f{ centerX, top - 0.1f, centerZ }, Vector3f{ halfX, 0.1f, halfZ });
		}

		struct Loaded final
		{
			NavMesh mesh{};
			std::unique_ptr<NavMeshQuery> query{};
		};

		[[nodiscard]] std::unique_ptr<Loaded> BuildAndLoad(const NavGeometry& geometry, const NavBuildSettings& settings = NavBuildSettings{})
		{
			const NavMeshBuildResult result{ BuildNavMesh(geometry, settings) };
			EXPECT_TRUE(result.succeeded) << reinterpret_cast<const char*>(result.error.c_str());
			auto loaded{ std::make_unique<Loaded>() };
			EXPECT_TRUE(loaded->mesh.Load(result.data));
			loaded->query = std::make_unique<NavMeshQuery>(loaded->mesh);
			return loaded;
		}

		[[nodiscard]] bool SameBytes(const NavMeshData& a, const NavMeshData& b)
		{
			return a.bytes.Num() == b.bytes.Num() && std::memcmp(a.bytes.GetData(), b.bytes.GetData(), a.bytes.Num()) == 0;
		}
	}

	/** リンク: 4 m の溝で分かれた 2 つの島が、双方向のリンクでつながる(リンクが無ければ届かない)。 */
	TEST(NavMeshUpdate, OffMeshLinkConnectsIslands)
	{
		NavGeometry geometry{};
		AddFloor(geometry, -6.0f, 0.0f, 4.0f, 4.0f); // x = −10〜−2
		AddFloor(geometry, 6.0f, 0.0f, 4.0f, 4.0f);  // x = +2〜+10
		const Vector3f start{ -6.0f, 0.0f, 0.0f };
		const Vector3f end{ 6.0f, 0.0f, 0.0f };
		{
			const auto nav{ BuildAndLoad(geometry) };
			EXPECT_EQ(nav->query->FindPath(start, end).status, NavQueryStatus::Partial) << "前提: リンクが無ければ届かない";
		}
		geometry.AddOffMeshLink(NavOffMeshLink{ Vector3f{ -3.0f, 0.0f, 0.0f }, Vector3f{ 3.0f, 0.0f, 0.0f } });
		const auto nav{ BuildAndLoad(geometry) };
		const NavPath path{ nav->query->FindPath(start, end) };
		ASSERT_EQ(path.status, NavQueryStatus::Success);
		bool crossesGap{ false };
		for (size_t i{ 1 }; i < path.points.Num(); ++i)
		{
			crossesGap = crossesGap || (path.points[i - 1].GetX() < -2.0f && path.points[i].GetX() > 2.0f);
		}
		EXPECT_TRUE(crossesGap) << "リンクの区間で溝を越える";
	}

	/** 一方通行のリンク(飛び降り): 高い台 → 床へは降りられるが、床 → 台へは戻れない。 */
	TEST(NavMeshUpdate, OneWayLinkIsOneWay)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 4.0f);
		geometry.AddBox(Vector3f{ -6.0f, 1.0f, 0.0f }, Vector3f{ 3.0f, 1.0f, 3.0f }); // 上面 2 m の台(x = −9〜−3)
		NavOffMeshLink drop{};
		drop.start = Vector3f{ -3.4f, 2.0f, 0.0f };
		drop.end = Vector3f{ -1.5f, 0.0f, 0.0f };
		drop.bidirectional = false;
		geometry.AddOffMeshLink(drop);
		const auto nav{ BuildAndLoad(geometry) };
		EXPECT_EQ(nav->query->FindPath(Vector3f{ -6.0f, 2.0f, 0.0f }, Vector3f{ 6.0f, 0.0f, 0.0f }).status, NavQueryStatus::Success)
			<< "台から飛び降りられる";
		EXPECT_EQ(nav->query->FindPath(Vector3f{ 6.0f, 0.0f, 0.0f }, Vector3f{ -6.0f, 2.0f, 0.0f }).status, NavQueryStatus::Partial)
			<< "床から台へは戻れない";
	}

	/** エリアのコスト: 床の中央を横切る帯(エリア 5)は、コスト 1 なら真っすぐ通り、コスト 100 なら帯の切れ目まで回り込む。 */
	TEST(NavMeshUpdate, AreaCostMakesPathsAvoidExpensiveAreas)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		// 帯 = エリアの箱で塗る。x = −1〜+1、z = −10〜+6(z = +6〜+10 は通常の床)。
		constexpr NavAreaId kMud{ 5 };
		geometry.AddAreaBox(Vector3f{ -1.0f, -1.0f, -10.0f }, Vector3f{ 1.0f, 1.0f, 6.0f }, kMud);
		const auto nav{ BuildAndLoad(geometry) };
		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };

		const NavPath cheap{ nav->query->FindPath(start, end) };
		ASSERT_EQ(cheap.status, NavQueryStatus::Success);
		EXPECT_LT(cheap.Length(), 11.0f) << "コスト 1 なら帯を真っすぐ横切る";

		nav->query->SetAreaCost(kMud, 100.0f);
		EXPECT_FLOAT_EQ(nav->query->GetAreaCost(kMud), 100.0f);
		const NavPath expensive{ nav->query->FindPath(start, end) };
		ASSERT_EQ(expensive.status, NavQueryStatus::Success);
		EXPECT_GT(expensive.Length(), 20.0f) << "高いコストの帯を避けて切れ目(z > 6)まで回り込む";
	}

	/** 障害物の箱: 形を足さずに歩ける面へ穴を開ける(中の最寄り点は箱の外 + 半径)。 */
	TEST(NavMeshUpdate, ObstacleBoxCarvesAHole)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		geometry.AddObstacleBox(Vector3f{ -2.0f, -1.0f, -2.0f }, Vector3f{ 2.0f, 2.0f, 2.0f });
		const auto nav{ BuildAndLoad(geometry) };
		Vector3f nearest{};
		ASSERT_TRUE(nav->query->FindNearestPoint(Vector3f{ 0.0f, 0.0f, 0.0f }, nearest, Vector3f{ 4.0f, 2.0f, 4.0f }));
		EXPECT_GE((std::max)(std::abs(nearest.GetX()), std::abs(nearest.GetZ())), 2.0f + NavAgentSettings{}.radius - 0.2f)
			<< "箱の中(と半径ぶんの周り)は歩けない";
	}

	/**
	* タイル単位の作り直し: 形を変えた所にかかるタイルだけを作って差し替えると、全体を作り直したのとバイト一致する。
	* 変えないタイルは作らない(差し替えの対象は変えた箱にかかるタイルだけ)。
	*/
	TEST(NavMeshUpdate, PartialTileRebuildMatchesFullRebuild)
	{
		NavBuildSettings settings{};
		settings.tileSize = 16.0f;
		NavGeometry before{};
		AddFloor(before, 0.0f, 0.0f, 40.0f, 40.0f);
		NavGeometry after{ before };
		const NavBounds changed{ Vector3f{ 4.0f, 0.0f, 4.0f }, Vector3f{ 8.0f, 2.0f, 8.0f } };
		after.AddBox(Vector3f{ 6.0f, 1.0f, 6.0f }, Vector3f{ 2.0f, 1.0f, 2.0f }); // 変えた所 = 新しい柱

		NavMesh mesh{};
		ASSERT_TRUE(mesh.Load(BuildNavMesh(before, settings).data));
		const TArray<NavTileCoord> dirty{ NavTilesOverlapping(settings, changed) };
		ASSERT_GE(dirty.Num(), 1u);
		EXPECT_LE(dirty.Num(), 4u) << "変えた箱(4 m)にかかるタイルだけ";
		const NavTileBuildResult rebuilt{ BuildNavMeshTiles(after, settings, {}, { dirty.GetData(), dirty.Num() }) };
		ASSERT_TRUE(rebuilt.succeeded) << reinterpret_cast<const char*>(rebuilt.error.c_str());
		EXPECT_EQ(rebuilt.tiles.Num(), dirty.Num());
		ASSERT_TRUE(mesh.ReplaceTiles({ rebuilt.tiles.GetData(), rebuilt.tiles.Num() }));

		const NavMeshBuildResult full{ BuildNavMesh(after, settings) };
		ASSERT_TRUE(full.succeeded);
		EXPECT_TRUE(SameBytes(mesh.Save(), full.data)) << "部分更新 = 全体の作り直し";
	}

	/** 空のナビメッシュをタイル単位で埋めても、全体構築とバイト一致する。歩ける面の無いタイルを渡すと消える。 */
	TEST(NavMeshUpdate, EmptyMeshFilledByTilesAndTilesCanBeRemoved)
	{
		NavBuildSettings settings{};
		settings.tileSize = 16.0f;
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 20.0f, 20.0f);
		NavMesh mesh{};
		ASSERT_TRUE(mesh.InitializeEmpty(settings));
		EXPECT_EQ(mesh.GetTileCount(), 0u);
		const TArray<NavTileCoord> all{ NavTilesOverlapping(settings, NavBounds{ Vector3f{ -20.0f, -1.0f, -20.0f }, Vector3f{ 20.0f, 1.0f, 20.0f } }) };
		const NavTileBuildResult tiles{ BuildNavMeshTiles(geometry, settings, {}, { all.GetData(), all.Num() }) };
		ASSERT_TRUE(tiles.succeeded);
		ASSERT_TRUE(mesh.ReplaceTiles({ tiles.tiles.GetData(), tiles.tiles.Num() }));
		const NavMeshBuildResult full{ BuildNavMesh(geometry, settings) };
		EXPECT_EQ(mesh.GetTileCount(), full.tileCount);
		EXPECT_TRUE(SameBytes(mesh.Save(), full.data));

		// 形を消したタイルを渡すと、そのタイル(存在するもの)だけがちょうど 1 枚消え、保存からも消える。
		const TArray<NavMeshTileView> present{ ListNavMeshTiles(full.data) };
		ASSERT_GE(present.Num(), 2u);
		const NavTileCoord target{ present[0].tileX, present[0].tileZ };
		const NavTileBuildResult removed{ BuildNavMeshTiles(NavGeometry{}, settings, {}, { &target, 1 }) };
		ASSERT_TRUE(removed.succeeded);
		ASSERT_EQ(removed.tiles.Num(), 1u);
		EXPECT_EQ(removed.tiles[0].bytes.Num(), 0u);
		const uint32_t countBefore{ mesh.GetTileCount() };
		ASSERT_TRUE(mesh.ReplaceTiles({ removed.tiles.GetData(), 1 }));
		EXPECT_EQ(mesh.GetTileCount(), countBefore - 1);
		const NavMeshData saved{ mesh.Save() };
		for (const NavMeshTileView& tile : ListNavMeshTiles(saved))
		{
			EXPECT_FALSE(tile.tileX == target.x && tile.tileZ == target.z) << "消したタイルが保存に残っている";
		}
		EXPECT_EQ(ListNavMeshTiles(saved).Num(), present.Num() - 1);
	}

	/**
	* 差し替えの失敗: 足せないタイルを渡すと false を返し、元のタイルはそのまま残る(穴を開けない)。
	* (1) 見出しが壊れた・番号が違うタイル = 外す前に断る。(2) 版だけが違うタイル = 外した後で Detour が断る → 元のタイルへ戻す(戻しの経路)。
	*/
	TEST(NavMeshUpdate, FailedReplaceKeepsOriginalTile)
	{
		NavBuildSettings settings{};
		settings.tileSize = 16.0f;
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 20.0f, 20.0f);
		const NavMeshBuildResult full{ BuildNavMesh(geometry, settings) };
		ASSERT_TRUE(full.succeeded);
		NavMesh mesh{};
		ASSERT_TRUE(mesh.Load(full.data));
		const TArray<NavMeshTileView> present{ ListNavMeshTiles(full.data) };
		ASSERT_GE(present.Num(), 2u);
		const NavTileCoord target{ present[0].tileX, present[0].tileZ };
		const NavTileBuildResult rebuilt{ BuildNavMeshTiles(geometry, settings, {}, { &target, 1 }) };
		ASSERT_TRUE(rebuilt.succeeded);
		ASSERT_EQ(rebuilt.tiles.Num(), 1u);
		ASSERT_GT(rebuilt.tiles[0].bytes.Num(), 64u);
		const uint32_t countBefore{ mesh.GetTileCount() };

		const auto expectUnchanged = [&](const char* what)
		{
			EXPECT_EQ(mesh.GetTileCount(), countBefore) << what;
			EXPECT_TRUE(SameBytes(mesh.Save(), full.data)) << what;
			NavMeshQuery query{ mesh };
			Vector3f nearest{};
			// タイルの中心を床(±20 m)の内側へ寄せた点(端のタイルの中心は床の外)。
			const auto inside = [&](const int32_t tile) { return std::clamp((static_cast<float>(tile) + 0.5f) * settings.tileSize, -18.0f, 18.0f); };
			EXPECT_TRUE(query.FindNearestPoint(Vector3f{ inside(target.x), 0.0f, inside(target.z) }, nearest, Vector3f{ 1.0f, 2.0f, 1.0f })) << what;
		};

		NavBuiltTile garbage{ rebuilt.tiles[0] };
		std::memset(garbage.bytes.GetData(), 0, garbage.bytes.Num());
		EXPECT_FALSE(mesh.ReplaceTiles({ &garbage, 1 }));
		expectUnchanged("壊れた見出し");

		NavBuiltTile shifted{ rebuilt.tiles[0] };
		shifted.coord.x += 7; // 見出しの番号と違う
		EXPECT_FALSE(mesh.ReplaceTiles({ &shifted, 1 }));
		EXPECT_EQ(mesh.GetTileCount(), countBefore) << "番号違いのタイルが別の枠へ入った";

		// 版だけ壊す: 見出しの検査は通り、元のタイルを外した後の addTile が DT_WRONG_VERSION で失敗する。
		// (dtMeshHeader の先頭は int magic・int version。版は 4 バイト目から)
		NavBuiltTile wrongVersion{ rebuilt.tiles[0] };
		const int32_t badVersion{ 0x7fff };
		std::memcpy(wrongVersion.bytes.GetData() + sizeof(int32_t), &badVersion, sizeof(badVersion));
		EXPECT_FALSE(mesh.ReplaceTiles({ &wrongVersion, 1 }));
		expectUnchanged("版違い(戻しの経路)");

		// 失敗の後でも正しいタイルなら差し替えられる。
		EXPECT_TRUE(mesh.ReplaceTiles({ rebuilt.tiles.GetData(), 1 }));
		EXPECT_TRUE(SameBytes(mesh.Save(), full.data));
	}

	/** リンクの識別子は入力の並び順に依存しない: 遠くのリンクを先頭へ足しても、元のリンクのタイルのバイト列は変わらない。 */
	TEST(NavMeshUpdate, LinkIdsDoNotDependOnInputOrder)
	{
		NavGeometry base{};
		AddFloor(base, 0.0f, 0.0f, 10.0f, 10.0f);
		AddFloor(base, 200.0f, 0.0f, 10.0f, 10.0f);
		const NavOffMeshLink nearLink{ Vector3f{ -2.0f, 0.0f, 0.0f }, Vector3f{ 2.0f, 0.0f, 0.0f } };
		NavGeometry withNear{ base };
		withNear.AddOffMeshLink(nearLink);
		NavGeometry withBoth{ base };
		withBoth.AddOffMeshLink(NavOffMeshLink{ Vector3f{ 198.0f, 0.0f, 0.0f }, Vector3f{ 202.0f, 0.0f, 0.0f } }); // 遠くのリンクが先
		withBoth.AddOffMeshLink(nearLink);
		const NavMeshBuildResult a{ BuildNavMesh(withNear, NavBuildSettings{}) };
		const NavMeshBuildResult b{ BuildNavMesh(withBoth, NavBuildSettings{}) };
		ASSERT_TRUE(a.succeeded);
		ASSERT_TRUE(b.succeeded);
		uint32_t compared{ 0 };
		for (const NavMeshTileView& tileA : ListNavMeshTiles(a.data))
		{
			for (const NavMeshTileView& tileB : ListNavMeshTiles(b.data))
			{
				if (tileA.tileX == tileB.tileX && tileA.tileZ == tileB.tileZ && tileA.tileX < 3)
				{
					ASSERT_EQ(tileA.bytes.size(), tileB.bytes.size());
					EXPECT_EQ(std::memcmp(tileA.bytes.data(), tileB.bytes.data(), tileA.bytes.size()), 0)
						<< "タイル (" << tileA.tileX << ", " << tileA.tileZ << ") が遠くのリンクで変わった";
					++compared;
				}
			}
		}
		EXPECT_GT(compared, 0u);
	}

	/** tileSize が cellSize で割り切れない設定は失敗する(格子の幅がずれて 128 m のセクタに揃わない)。既定は割り切れる。 */
	TEST(NavMeshUpdate, TileSizeMustBeAMultipleOfCellSize)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		NavBuildSettings bad{};
		bad.cellSize = 0.15f; // 32 / 0.15 = 213.33…
		const NavMeshBuildResult result{ BuildNavMesh(geometry, bad) };
		EXPECT_FALSE(result.succeeded);
		EXPECT_FALSE(result.error.IsEmpty());
		const NavMeshBuildResult good{ BuildNavMesh(geometry, NavBuildSettings{}) };
		ASSERT_TRUE(good.succeeded);
		// タイル幅 = ちょうど 32 m: x = 31.9 はタイル 0、x = 32.1 はタイル 1。
		const TArray<NavTileCoord> left{ NavTilesOverlapping(NavBuildSettings{}, NavBounds{ Vector3f{ 15.0f, 0.0f, 15.0f }, Vector3f{ 16.0f, 0.0f, 16.0f } }) };
		ASSERT_EQ(left.Num(), 1u);
		EXPECT_EQ(left[0].x, 0);
	}

	/** 保存 → 読み込みの往復でバイト一致(焼き込みの保存形式)。 */
	TEST(NavMeshUpdate, SaveRoundTripsThroughLoad)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 30.0f, 30.0f);
		geometry.AddOffMeshLink(NavOffMeshLink{ Vector3f{ -2.0f, 0.0f, 0.0f }, Vector3f{ 2.0f, 0.0f, 0.0f } });
		const NavMeshBuildResult built{ BuildNavMesh(geometry, NavBuildSettings{}) };
		ASSERT_TRUE(built.succeeded);
		NavMesh mesh{};
		ASSERT_TRUE(mesh.Load(built.data));
		EXPECT_TRUE(SameBytes(mesh.Save(), built.data));
	}
}
