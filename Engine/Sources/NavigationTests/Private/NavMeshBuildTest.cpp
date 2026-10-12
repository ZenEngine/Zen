#include <ZnNavigation/NavGeometry.h>
#include <ZnNavigation/NavMesh.h>
#include <ZnNavigation/NavMeshBuilder.h>

#include <ZnCore/Math/MathUtility.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

// Navigation モジュール(N1)の構築とクエリ(Docs/Design/Navigation.md)。形は全部合成で、正解は閉じた式か幾何の性質。
namespace zen::test
{
	using namespace zen::nav;

	namespace
	{
		/** 上面が y = top の床(厚さ 0.2 m)。 */
		void AddFloor(NavGeometry& geometry, const float centerX, const float centerZ, const float halfX, const float halfZ, const float top = 0.0f)
		{
			geometry.AddBox(Vector3f{ centerX, top - 0.1f, centerZ }, Vector3f{ halfX, 0.1f, halfZ });
		}

		[[nodiscard]] NavMeshBuildResult BuildOrFail(const NavGeometry& geometry, const NavBuildSettings& settings = NavBuildSettings{})
		{
			NavMeshBuildResult result{ BuildNavMesh(geometry, settings) };
			EXPECT_TRUE(result.succeeded) << reinterpret_cast<const char*>(result.error.c_str());
			return result;
		}

		struct LoadedNav final
		{
			NavMesh mesh{};
			std::unique_ptr<NavMeshQuery> query{};
		};

		[[nodiscard]] std::unique_ptr<LoadedNav> Load(const NavMeshBuildResult& result)
		{
			auto loaded{ std::make_unique<LoadedNav>() };
			EXPECT_TRUE(loaded->mesh.Load(result.data));
			loaded->query = std::make_unique<NavMeshQuery>(loaded->mesh);
			EXPECT_TRUE(loaded->query->IsValid());
			return loaded;
		}

		[[nodiscard]] float Distance(const Vector3f& a, const Vector3f& b)
		{
			return (a - b).Length();
		}

		/** 4 点の四角形(a→b→c→d、上から見て反時計回り)を 2 三角形で足す。 */
		void AddQuad(NavGeometry& geometry, const Vector3f& a, const Vector3f& b, const Vector3f& c, const Vector3f& d)
		{
			const Vector3f vertices[4]{ a, b, c, d };
			const uint32_t indices[6]{ 0, 2, 1, 0, 3, 2 };
			geometry.AddTriangles(vertices, indices);
		}
	}

	/** 平らな床: 角から角への経路は直線(2 点)で、長さは直線距離。 */
	TEST(NavMeshBuild, FlatFloorPathIsStraight)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		const NavMeshBuildResult result{ BuildOrFail(geometry) };
		ASSERT_TRUE(result.succeeded);
		EXPECT_EQ(result.tileCount, 4u) << "格子はワールド原点に固定 = 原点を中心とする 20 m の床は 4 タイル(32 m)にまたがる";
		EXPECT_GT(result.polygonCount, 0u);

		const auto nav{ Load(result) };
		const Vector3f start{ -8.0f, 0.0f, -8.0f };
		const Vector3f end{ 8.0f, 0.0f, 8.0f };
		const NavPath path{ nav->query->FindPath(start, end) };
		ASSERT_EQ(path.status, NavQueryStatus::Success);
		ASSERT_EQ(path.points.Num(), 2u);
		EXPECT_NEAR(path.Length(), Distance(start, end), 0.05f);
		for (const Vector3f& point : path.points)
		{
			EXPECT_NEAR(point.GetY(), 0.0f, 0.15f) << "経路は床の上";
		}
	}

	/** 床の端からエージェント半径ぶん内側までしか歩けない(縁の削り込み)。 */
	TEST(NavMeshBuild, WalkableAreaIsErodedByAgentRadius)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		const auto nav{ Load(BuildOrFail(geometry)) };
		Vector3f nearest{};
		ASSERT_TRUE(nav->query->FindNearestPoint(Vector3f{ 10.5f, 0.0f, 0.0f }, nearest));
		const float radius{ NavAgentSettings{}.radius };
		EXPECT_LE(nearest.GetX(), 10.0f - radius + 0.2f) << "縁から半径ぶん(+ セル 1 つ程度)内側";
		EXPECT_GE(nearest.GetX(), 10.0f - radius - 0.4f);
	}

	/** 壁に隙間があれば回り込む: 経路は 3 点以上で、直線より長く、壁を貫かない。 */
	TEST(NavMeshBuild, WallWithGapForcesDetourThroughTheGap)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		// x = 0 の壁(厚さ 0.4・高さ 2)。z = −10〜+6、z = +6〜+10 が隙間(幅 4 m)。
		geometry.AddBox(Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
		const auto nav{ Load(BuildOrFail(geometry)) };

		const Vector3f start{ -5.0f, 0.0f, -5.0f };
		const Vector3f end{ 5.0f, 0.0f, -5.0f };
		const NavPath path{ nav->query->FindPath(start, end) };
		ASSERT_EQ(path.status, NavQueryStatus::Success);
		ASSERT_GE(path.points.Num(), 3u);
		EXPECT_GT(path.Length(), Distance(start, end) + 10.0f) << "隙間(z > 6)まで回り込む";
		// 壁を横切る区間(x の符号が変わる)は、隙間の高さ(z ≥ 6)でなければならない。
		for (size_t i{ 1 }; i < path.points.Num(); ++i)
		{
			const Vector3f& a{ path.points[i - 1] };
			const Vector3f& b{ path.points[i] };
			if ((a.GetX() < 0.0f) != (b.GetX() < 0.0f))
			{
				const float t{ a.GetX() / (a.GetX() - b.GetX()) };
				const float zAtWall{ a.GetZ() + (b.GetZ() - a.GetZ()) * t };
				EXPECT_GE(zAtWall, 6.0f) << "壁を貫いている(区間 " << i << ")";
			}
		}
	}

	/** つながっていない島へは届かない: Partial で、最後の点は始点側の島の上。 */
	TEST(NavMeshBuild, UnreachableIslandReturnsPartialPath)
	{
		NavGeometry geometry{};
		AddFloor(geometry, -6.0f, 0.0f, 4.0f, 4.0f); // x = −10〜−2
		AddFloor(geometry, 6.0f, 0.0f, 4.0f, 4.0f);  // x = +2〜+10(間に 4 m の溝)
		const auto nav{ Load(BuildOrFail(geometry)) };

		const NavPath path{ nav->query->FindPath(Vector3f{ -6.0f, 0.0f, 0.0f }, Vector3f{ 6.0f, 0.0f, 0.0f }) };
		ASSERT_EQ(path.status, NavQueryStatus::Partial);
		ASSERT_GE(path.points.Num(), 1u);
		EXPECT_LT(path.points[path.points.Num() - 1].GetX(), -2.0f) << "始点側の島の端で止まる";
	}

	/** 段差: 登れる高さ(0.3 m < 0.45 m)の台へは届き、登れない高さ(0.8 m)の台へは届かない。 */
	TEST(NavMeshBuild, StepHeightLimitsClimbing)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 12.0f, 6.0f);
		geometry.AddBox(Vector3f{ -6.0f, 0.15f, 0.0f }, Vector3f{ 2.0f, 0.15f, 2.0f }); // 上面 0.3 m
		geometry.AddBox(Vector3f{ 6.0f, 0.4f, 0.0f }, Vector3f{ 2.0f, 0.4f, 2.0f });    // 上面 0.8 m
		const auto nav{ Load(BuildOrFail(geometry)) };

		const Vector3f start{ 0.0f, 0.0f, -4.0f };
		const NavPath low{ nav->query->FindPath(start, Vector3f{ -6.0f, 0.3f, 0.0f }) };
		EXPECT_EQ(low.status, NavQueryStatus::Success) << "0.3 m の段は登れる";
		const NavPath high{ nav->query->FindPath(start, Vector3f{ 6.0f, 0.8f, 0.0f }) };
		EXPECT_EQ(high.status, NavQueryStatus::Partial) << "0.8 m の段は登れない";
	}

	/** 傾斜: 30° の坂の上の台へは届き、70° の坂の上の台へは届かない(最大傾斜 50°)。 */
	TEST(NavMeshBuild, SlopeLimitBlocksSteepRamps)
	{
		const auto buildRamp = [](const float degrees)
		{
			NavGeometry geometry{};
			AddFloor(geometry, -6.0f, 0.0f, 6.0f, 4.0f); // x = −12〜0 の床
			// x = 0 から +X へ登る坂(高さ 2 m)と、その上の台(x = run〜run + 8)。
			const float rise{ 2.0f };
			const float run{ rise / std::tan(Math::DegreesToRadians(degrees)) };
			AddQuad(geometry, Vector3f{ 0.0f, 0.0f, -4.0f }, Vector3f{ run, rise, -4.0f }, Vector3f{ run, rise, 4.0f }, Vector3f{ 0.0f, 0.0f, 4.0f });
			AddFloor(geometry, run + 4.0f, 0.0f, 4.0f, 4.0f, rise);
			return geometry;
		};
		const NavGeometry gentle{ buildRamp(30.0f) };
		const auto gentleNav{ Load(BuildOrFail(gentle)) };
		const float gentleRun{ 2.0f / std::tan(Math::DegreesToRadians(30.0f)) };
		EXPECT_EQ(gentleNav->query->FindPath(Vector3f{ -8.0f, 0.0f, 0.0f }, Vector3f{ gentleRun + 4.0f, 2.0f, 0.0f }).status,
			NavQueryStatus::Success) << "30° は登れる";

		const NavGeometry steep{ buildRamp(70.0f) };
		const auto steepNav{ Load(BuildOrFail(steep)) };
		const float steepRun{ 2.0f / std::tan(Math::DegreesToRadians(70.0f)) };
		EXPECT_EQ(steepNav->query->FindPath(Vector3f{ -8.0f, 0.0f, 0.0f }, Vector3f{ steepRun + 4.0f, 2.0f, 0.0f }).status,
			NavQueryStatus::Partial) << "70° は登れない";
	}

	/** 高さの格子の穴(地形の MaterialID 255 = 物理の FLT_MAX)は歩けない: 中央の穴を回り込む。 */
	TEST(NavMeshBuild, HeightGridHolesAreNotWalkable)
	{
		constexpr uint32_t kPoints{ 41 }; // 20 m × 20 m、0.5 m 間隔
		std::vector<float> heights(kPoints * kPoints, 0.0f);
		for (uint32_t z{ 14 }; z <= 26; ++z) // 中央 6 m × 6 m(x, z = 7〜13 m)
		{
			for (uint32_t x{ 14 }; x <= 26; ++x)
			{
				heights[z * kPoints + x] = 3.4e38f;
			}
		}
		NavGeometry geometry{};
		geometry.AddHeightGrid(Vector3f{ 0.0f, 0.0f, 0.0f }, 0.5f, kPoints, kPoints, heights, kNavAreaWalkable, 3.0e38f);
		const auto nav{ Load(BuildOrFail(geometry)) };

		Vector3f nearest{};
		ASSERT_TRUE(nav->query->FindNearestPoint(Vector3f{ 10.0f, 0.0f, 10.0f }, nearest, Vector3f{ 6.0f, 4.0f, 6.0f }));
		EXPECT_GE((std::max)(std::abs(nearest.GetX() - 10.0f), std::abs(nearest.GetZ() - 10.0f)), 3.0f) << "穴の中に歩ける面がある";

		const Vector3f start{ 2.0f, 0.0f, 10.0f };
		const Vector3f end{ 18.0f, 0.0f, 10.0f };
		const NavPath path{ nav->query->FindPath(start, end) };
		ASSERT_EQ(path.status, NavQueryStatus::Success);
		EXPECT_GT(path.Length(), Distance(start, end) + 1.0f) << "穴を回り込む";
	}

	/** 広い床を小さいタイルに分けても、タイルをまたぐ経路は直線のまま引ける。 */
	TEST(NavMeshBuild, PathCrossesTileBoundaries)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 50.0f, 50.0f);
		NavBuildSettings settings{};
		settings.tileSize = 16.0f;
		const NavMeshBuildResult result{ BuildOrFail(geometry, settings) };
		ASSERT_TRUE(result.succeeded);
		EXPECT_GE(result.tileCount, 36u) << "100 m / 16 m = 7 × 7 のタイル";

		const auto nav{ Load(result) };
		EXPECT_EQ(nav->mesh.GetTileCount(), result.tileCount);
		EXPECT_EQ(nav->mesh.GetPolygonCount(), result.polygonCount);
		const Vector3f start{ -45.0f, 0.0f, -45.0f };
		const Vector3f end{ 45.0f, 0.0f, 45.0f };
		const NavPath path{ nav->query->FindPath(start, end) };
		ASSERT_EQ(path.status, NavQueryStatus::Success);
		EXPECT_NEAR(path.Length(), Distance(start, end), 0.5f) << "タイル境界で折れない";
	}

	/** 同じ入力なら構築結果はバイト一致する(逐次構築の契約)。 */
	TEST(NavMeshBuild, BuildIsDeterministic)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 30.0f, 30.0f);
		geometry.AddBox(Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
		geometry.AddBox(Vector3f{ 10.0f, 0.15f, 10.0f }, Vector3f{ 3.0f, 0.15f, 3.0f });
		NavBuildSettings settings{};
		settings.tileSize = 16.0f;
		const NavMeshBuildResult a{ BuildOrFail(geometry, settings) };
		const NavMeshBuildResult b{ BuildOrFail(geometry, settings) };
		ASSERT_EQ(a.data.bytes.Num(), b.data.bytes.Num());
		EXPECT_EQ(std::memcmp(a.data.bytes.GetData(), b.data.bytes.GetData(), a.data.bytes.Num()), 0);
	}

	/** 直列化の往復と、壊れたデータの拒否。 */
	TEST(NavMeshBuild, LoadRejectsCorruptData)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		const NavMeshBuildResult result{ BuildOrFail(geometry) };
		ASSERT_TRUE(result.succeeded);

		NavMesh mesh{};
		EXPECT_TRUE(mesh.Load(result.data));
		EXPECT_TRUE(mesh.IsLoaded());

		NavMeshData badMagic{ result.data };
		badMagic.bytes[0] ^= 0xFF;
		EXPECT_FALSE(mesh.Load(badMagic));
		EXPECT_FALSE(mesh.IsLoaded()) << "失敗したら空";

		NavMeshData truncated{};
		truncated.bytes.Resize(result.data.bytes.Num() - 16);
		std::memcpy(truncated.bytes.GetData(), result.data.bytes.GetData(), truncated.bytes.Num());
		EXPECT_FALSE(mesh.Load(truncated));

		EXPECT_FALSE(mesh.Load(NavMeshData{}));
		NavMeshQuery query{ mesh };
		EXPECT_FALSE(query.IsValid()) << "読んでいないナビメッシュへのクエリは無効";
		EXPECT_EQ(query.FindPath(Vector3f{ 0.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }).status, NavQueryStatus::Failed);
	}

	/** レイ: 壁を横切ると縁に当たり、開けた所では当たらない。 */
	TEST(NavMeshBuild, RaycastStopsAtWalls)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		geometry.AddBox(Vector3f{ 0.0f, 1.0f, -2.0f }, Vector3f{ 0.2f, 1.0f, 8.0f });
		const auto nav{ Load(BuildOrFail(geometry)) };

		const NavRaycastHit blocked{ nav->query->Raycast(Vector3f{ -5.0f, 0.0f, -5.0f }, Vector3f{ 5.0f, 0.0f, -5.0f }) };
		ASSERT_EQ(blocked.status, NavQueryStatus::Success);
		EXPECT_TRUE(blocked.hit);
		EXPECT_NEAR(-5.0f + 10.0f * blocked.fraction, -0.2f - NavAgentSettings{}.radius, 0.3f) << "壁の手前(半径ぶん)で止まる";

		const NavRaycastHit open{ nav->query->Raycast(Vector3f{ -5.0f, 0.0f, -5.0f }, Vector3f{ -5.0f, 0.0f, 5.0f }) };
		ASSERT_EQ(open.status, NavQueryStatus::Success);
		EXPECT_FALSE(open.hit);
	}

	/** デバッグ表示の辺: 床の外周(境界)が出る。 */
	TEST(NavMeshBuild, DebugEdgesIncludeTheBoundary)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		const auto nav{ Load(BuildOrFail(geometry)) };
		TArray<Vector3f> boundary{};
		TArray<Vector3f> inner{};
		nav->mesh.CollectDebugEdges(boundary, inner);
		ASSERT_GE(boundary.Num(), 8u);
		EXPECT_EQ(boundary.Num() % 2, 0u);
		float perimeter{ 0.0f };
		for (size_t i{ 0 }; i + 1 < boundary.Num(); i += 2)
		{
			perimeter += (boundary[i + 1] - boundary[i]).Length();
		}
		const float side{ 2.0f * (10.0f - NavAgentSettings{}.radius) };
		EXPECT_NEAR(perimeter, 4.0f * side, 2.0f) << "外周 = 削り込んだ正方形の周";
	}

	/** 形が空・設定が不正なら失敗し、理由が付く。 */
	TEST(NavMeshBuild, RejectsEmptyGeometryAndBadSettings)
	{
		const NavMeshBuildResult empty{ BuildNavMesh(NavGeometry{}, NavBuildSettings{}) };
		EXPECT_FALSE(empty.succeeded);
		EXPECT_FALSE(empty.error.IsEmpty());

		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 10.0f, 10.0f);
		NavBuildSettings bad{};
		bad.cellSize = 0.0f;
		EXPECT_FALSE(BuildNavMesh(geometry, bad).succeeded);
	}

	/** 格子はワールド原点に固定: タイル番号 = floor(座標 / tileSize)。原点の負の側は負の番号になる。 */
	TEST(NavMeshBuild, TilesAreAlignedToTheWorldGrid)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 16.0f, 16.0f, 8.0f, 8.0f);   // x, z = 8〜24 → タイル (0, 0) だけ
		AddFloor(geometry, -16.0f, 48.0f, 8.0f, 8.0f);  // x = −24〜−8, z = 40〜56 → タイル (−1, 1) だけ
		const NavMeshBuildResult result{ BuildOrFail(geometry) };
		ASSERT_TRUE(result.succeeded);
		const TArray<NavMeshTileView> tiles{ ListNavMeshTiles(result.data) };
		ASSERT_EQ(tiles.Num(), 2u);
		EXPECT_EQ(tiles[0].tileX, 0);
		EXPECT_EQ(tiles[0].tileZ, 0);
		EXPECT_EQ(tiles[1].tileX, -1);
		EXPECT_EQ(tiles[1].tileZ, 1);
	}

	/**
	* 遠くに形を足しても、関係ないタイルのバイト列は変わらない(部分更新・World Partition の前提)。
	* 足す形は高さも大きく違う(タイルの高さの範囲はそのタイルの三角形だけで決まる)。
	*/
	TEST(NavMeshBuild, AddingDistantGeometryKeepsOtherTilesIdentical)
	{
		NavGeometry base{};
		AddFloor(base, 16.0f, 16.0f, 14.0f, 14.0f); // タイル (0, 0) の中
		NavGeometry extended{ base };
		AddFloor(extended, 200.0f, 200.0f, 10.0f, 10.0f, 40.0f); // 遠く・高い所の床
		extended.AddBox(Vector3f{ -150.0f, -30.0f, 90.0f }, Vector3f{ 5.0f, 2.0f, 5.0f }); // 低い所の箱

		const NavMeshBuildResult a{ BuildOrFail(base) };
		const NavMeshBuildResult b{ BuildOrFail(extended) };
		ASSERT_TRUE(a.succeeded);
		ASSERT_TRUE(b.succeeded);
		EXPECT_GT(b.tileCount, a.tileCount);
		const TArray<NavMeshTileView> tilesA{ ListNavMeshTiles(a.data) };
		const TArray<NavMeshTileView> tilesB{ ListNavMeshTiles(b.data) };
		uint32_t compared{ 0 };
		for (const NavMeshTileView& tileA : tilesA)
		{
			for (const NavMeshTileView& tileB : tilesB)
			{
				if (tileA.tileX == tileB.tileX && tileA.tileZ == tileB.tileZ)
				{
					ASSERT_EQ(tileA.bytes.size(), tileB.bytes.size()) << "タイル (" << tileA.tileX << ", " << tileA.tileZ << ")";
					EXPECT_EQ(std::memcmp(tileA.bytes.data(), tileB.bytes.data(), tileA.bytes.size()), 0)
						<< "タイル (" << tileA.tileX << ", " << tileA.tileZ << ") が遠くの形で変わった";
					++compared;
				}
			}
		}
		EXPECT_EQ(compared, tilesA.Num()) << "元のタイルは全部残る";
	}

	/** 範囲の箱を渡すと、箱にかかるタイルだけを作り、箱の外の床は歩けない。 */
	TEST(NavMeshBuild, BoundsLimitTheBuild)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 100.0f, 100.0f);
		const NavBounds bounds[1]{ NavBounds{ Vector3f{ -10.0f, -5.0f, -10.0f }, Vector3f{ 10.0f, 5.0f, 10.0f } } };
		const NavMeshBuildResult result{ BuildNavMesh(geometry, NavBuildSettings{}, bounds) };
		ASSERT_TRUE(result.succeeded) << reinterpret_cast<const char*>(result.error.c_str());
		EXPECT_EQ(result.tileCount, 4u) << "箱(±10 m)にかかるタイルだけ";

		const auto nav{ Load(result) };
		const NavPath path{ nav->query->FindPath(Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 40.0f, 0.0f, 0.0f }, Vector3f{ 40.0f, 4.0f, 40.0f }) };
		ASSERT_EQ(path.status, NavQueryStatus::Success) << "終点は範囲内の最寄りに寄せられる";
		EXPECT_LE(path.points[path.points.Num() - 1].GetX(), 10.0f + 0.1f) << "範囲の外へは出ない";
	}

	/** タイルが maxTiles を超えたら、黙って捨てずに失敗する。 */
	TEST(NavMeshBuild, ExceedingMaxTilesFails)
	{
		NavGeometry geometry{};
		AddFloor(geometry, 0.0f, 0.0f, 50.0f, 50.0f);
		NavBuildSettings settings{};
		settings.tileSize = 16.0f;
		settings.maxTiles = 8;
		const NavMeshBuildResult result{ BuildNavMesh(geometry, settings) };
		EXPECT_FALSE(result.succeeded);
		EXPECT_FALSE(result.error.IsEmpty());
	}
}
