#include <ZnRenderer/TerrainCut.h>
#include <ZnRenderer/TerrainMorph.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <vector>

// 地形 quadtree cut(純関数)とジオモーフ規則(CPU 参照実装)の検証(Docs/Design/Terrain.md §3)。
namespace zen::test
{
	namespace
	{
		/** cook 順(粗→細・ルート先頭)の合成ノード表。 */
		struct SyntheticTerrain final
		{
			std::vector<TerrainCutNode> nodes{};
			TerrainCutParams params{};
			TerrainCutGrid grid{};

			SyntheticTerrain(const uint32_t sectorsX, const uint32_t sectorsZ, const uint32_t lodCount, const uint32_t maxNodes = 96)
			{
				params.sectorSizeMeters = 128.0f;
				params.sectorsX = sectorsX;
				params.sectorsZ = sectorsZ;
				params.lodCount = lodCount;
				params.maxNodes = maxNodes;
				for (uint32_t lod = lodCount; lod-- > 0;)
				{
					const uint32_t w{ (sectorsX + (1u << lod) - 1) >> lod };
					const uint32_t h{ (sectorsZ + (1u << lod) - 1) >> lod };
					for (uint32_t gz = 0; gz < h; ++gz)
					{
						for (uint32_t gx = 0; gx < w; ++gx)
						{
							TerrainCutNode node{};
							node.lod = lod;
							node.gridX = static_cast<int32_t>(gx);
							node.gridZ = static_cast<int32_t>(gz);
							node.minHeight = 0.0f;
							node.maxHeight = 10.0f;
							nodes.push_back(node);
						}
					}
					if (lod == lodCount - 1)
					{
						params.rootCount = w * h;
					}
				}
				params.nodes = Span<const TerrainCutNode>{ nodes.data(), nodes.size() };
				BuildTerrainCutGrid(params, grid);
			}

			[[nodiscard]] uint32_t Index(const uint32_t lod, const int32_t gx, const int32_t gz) const { return grid.NodeAt(lod, gx, gz); }

			/** cut が LOD0 セルを過不足なく 1 回ずつ覆うか。 */
			[[nodiscard]] bool CoversExactlyOnce(const std::vector<uint32_t>& cut) const
			{
				std::vector<uint32_t> hits(static_cast<size_t>(params.sectorsX) * params.sectorsZ, 0u);
				for (const uint32_t index : cut)
				{
					const TerrainCutNode& node{ nodes[index] };
					const uint32_t span{ 1u << node.lod };
					for (uint32_t dz = 0; dz < span; ++dz)
					{
						for (uint32_t dx = 0; dx < span; ++dx)
						{
							const uint32_t x{ static_cast<uint32_t>(node.gridX) * span + dx };
							const uint32_t z{ static_cast<uint32_t>(node.gridZ) * span + dz };
							if (x < params.sectorsX && z < params.sectorsZ)
							{
								++hits[static_cast<size_t>(z) * params.sectorsX + x];
							}
						}
					}
				}
				return std::all_of(hits.begin(), hits.end(), [](uint32_t h) { return h == 1u; });
			}

			[[nodiscard]] uint32_t MaxNeighbourLodDelta(const std::vector<uint32_t>& cut) const
			{
				uint32_t worst{ 0 };
				for (const uint32_t index : cut)
				{
					const TerrainCutNode& node{ nodes[index] };
					const int32_t dirs[4][2]{ { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
					for (const auto& d : dirs)
					{
						// 隣セル(同 LOD)を覆う cut ノードを祖先方向に探す。
						for (uint32_t l = node.lod; l < params.lodCount; ++l)
						{
							const uint32_t idx{ grid.NodeAt(l, (node.gridX + d[0]) >> (l - node.lod), (node.gridZ + d[1]) >> (l - node.lod)) };
							if (idx == kTerrainCutInvalidNode)
							{
								break;
							}
							if (std::binary_search(cut.begin(), cut.end(), idx))
							{
								worst = (std::max)(worst, l - node.lod);
								break;
							}
						}
					}
				}
				return worst;
			}
		};

		constexpr float kFar{ 1.0e6f };
	}

	TEST(TerrainCut, RootsOnlyWhenCameraFar)
	{
		SyntheticTerrain terrain{ 8, 8, 4 };
		std::vector<uint32_t> cut{};
		ComputeTerrainCut(terrain.params, terrain.grid, Vector3f{ 0.0f, kFar, 0.0f }, {}, cut);
		ASSERT_EQ(cut.size(), terrain.params.rootCount);
		for (uint32_t i = 0; i < cut.size(); ++i)
		{
			EXPECT_EQ(cut[i], i);
		}
		EXPECT_TRUE(terrain.CoversExactlyOnce(cut));
	}

	TEST(TerrainCut, NearCameraSplitsToLod0AndKeepsCoverageAndLodDelta)
	{
		SyntheticTerrain terrain{ 8, 8, 4, 256 };
		std::vector<uint32_t> cut{};
		const Vector3f camera{ 300.0f, 5.0f, 300.0f };
		ComputeTerrainCut(terrain.params, terrain.grid, camera, {}, cut);
		EXPECT_TRUE(std::is_sorted(cut.begin(), cut.end()));
		EXPECT_TRUE(terrain.CoversExactlyOnce(cut));
		EXPECT_LE(terrain.MaxNeighbourLodDelta(cut), 1u);
		// カメラ直下のセルは LOD0。
		const uint32_t under{ terrain.Index(0, 2, 2) };
		EXPECT_TRUE(std::binary_search(cut.begin(), cut.end(), under));
		EXPECT_LE(cut.size(), 256u);
	}

	TEST(TerrainCut, BudgetLimitsSplitsButNeverDropsNodes)
	{
		// 予算 6 < ルート 16: 分割は一切できないがルートは全部残る(穴を開けない)。
		SyntheticTerrain terrain{ 16, 16, 3, 6 };
		std::vector<uint32_t> cut{};
		ComputeTerrainCut(terrain.params, terrain.grid, Vector3f{ 100.0f, 5.0f, 100.0f }, {}, cut);
		EXPECT_EQ(cut.size(), terrain.params.rootCount);
		EXPECT_TRUE(terrain.CoversExactlyOnce(cut));

		// 予算 = ルート + 3(1 回の分割ぶん): 1 ノードだけ割れる。被覆は保つ。
		SyntheticTerrain tight{ 16, 16, 3, 16 + 3 };
		ComputeTerrainCut(tight.params, tight.grid, Vector3f{ 100.0f, 5.0f, 100.0f }, {}, cut);
		EXPECT_EQ(cut.size(), 16u + 3u);
		EXPECT_TRUE(tight.CoversExactlyOnce(cut));
	}

	TEST(TerrainCut, NonPowerOfTwoSectorCountIsCoveredExactly)
	{
		SyntheticTerrain terrain{ 3, 5, 3, 256 };
		std::vector<uint32_t> cut{};
		for (const Vector3f camera : { Vector3f{ 0.0f, kFar, 0.0f }, Vector3f{ 200.0f, 5.0f, 600.0f }, Vector3f{ 383.0f, 2.0f, 10.0f } })
		{
			ComputeTerrainCut(terrain.params, terrain.grid, camera, {}, cut);
			EXPECT_TRUE(terrain.CoversExactlyOnce(cut));
			EXPECT_LE(terrain.MaxNeighbourLodDelta(cut), 1u);
		}
	}

	TEST(TerrainCut, HysteresisKeepsSplitBetweenThresholds)
	{
		// 1 ルート(lod1・辺長 256)。分割距離 = 256 × scale(1)。
		SyntheticTerrain terrain{ 2, 2, 2, 256 };
		terrain.params.mergeHysteresis = 1.1f;
		const uint32_t root{ terrain.Index(1, 0, 0) };
		std::vector<uint32_t> split{};
		ComputeTerrainCut(terrain.params, terrain.grid, Vector3f{ -250.0f, 5.0f, 100.0f }, {}, split);
		EXPECT_EQ(split.size(), 4u); // 距離 250 < 256 → 分割

		// 距離 270: しきい値 256 を超えるが 256 × 1.1 = 281.6 未満。直前が分割済みなら維持、新規なら併合。
		std::vector<uint32_t> keep{};
		ComputeTerrainCut(terrain.params, terrain.grid, Vector3f{ -270.0f, 5.0f, 100.0f }, split, keep);
		EXPECT_EQ(keep.size(), 4u);
		std::vector<uint32_t> fresh{};
		ComputeTerrainCut(terrain.params, terrain.grid, Vector3f{ -270.0f, 5.0f, 100.0f }, {}, fresh);
		ASSERT_EQ(fresh.size(), 1u);
		EXPECT_EQ(fresh[0], root);

		// 距離 300: ヒステリシスを超えたら併合する。
		std::vector<uint32_t> merged{};
		ComputeTerrainCut(terrain.params, terrain.grid, Vector3f{ -300.0f, 5.0f, 100.0f }, split, merged);
		ASSERT_EQ(merged.size(), 1u);
		EXPECT_EQ(merged[0], root);

		// 孫まで割れていた状態(直前 cut に子が無い)でも「分割済み」と判定される。
		SyntheticTerrain deep{ 4, 4, 3, 256 };
		deep.params.mergeHysteresis = 1.1f;
		std::vector<uint32_t> deepSplit{};
		ComputeTerrainCut(deep.params, deep.grid, Vector3f{ -100.0f, 5.0f, 100.0f }, {}, deepSplit);
		ASSERT_GT(deepSplit.size(), 4u); // ルート(辺長 512)→ 子(256)→ 一部は孫(128)
		std::vector<uint32_t> deepKeep{};
		ComputeTerrainCut(deep.params, deep.grid, Vector3f{ -530.0f, 5.0f, 100.0f }, deepSplit, deepKeep);
		EXPECT_EQ(deepKeep.size(), 4u); // 距離 530 ∈ [512, 563.2) → ルートは分割を維持(子は併合)
	}

	TEST(TerrainCut, EdgeLodDeltaMarksCoarserNeighbourOnly)
	{
		// 4×4 セクタ・3 段。ルート 1 個の子 (0,0) だけを孫まで割る: 孫 4 個 + 子 3 個。
		SyntheticTerrain terrain{ 4, 4, 3, 256 };
		std::vector<uint32_t> cut{
			terrain.Index(0, 0, 0), terrain.Index(0, 1, 0), terrain.Index(0, 0, 1), terrain.Index(0, 1, 1),
			terrain.Index(1, 1, 0), terrain.Index(1, 0, 1), terrain.Index(1, 1, 1) };
		std::sort(cut.begin(), cut.end());
		ASSERT_TRUE(terrain.CoversExactlyOnce(cut));
		// 孫 (1,0): +X 隣 = 子 (1,0)(1 段粗い)→ bit4。-X 隣 = 孫 (0,0)(同 LOD)、-Z = 格子外、+Z = 孫 (1,1)。
		EXPECT_EQ(ComputeTerrainEdgeLodDelta(terrain.params, terrain.grid, cut, terrain.Index(0, 1, 0)), 1u << 4);
		// 孫 (1,1): +X 隣 (2,1) → 親格子 (1,0) = 子 (1,0) が cut → bit4。+Z 隣 (1,2) → 親格子 (0,1) = 子 (0,1) が cut → bit12。
		EXPECT_EQ(ComputeTerrainEdgeLodDelta(terrain.params, terrain.grid, cut, terrain.Index(0, 1, 1)), (1u << 4) | (1u << 12));
		// 孫 (0,0): 隣は同 LOD か格子外のみ。
		EXPECT_EQ(ComputeTerrainEdgeLodDelta(terrain.params, terrain.grid, cut, terrain.Index(0, 0, 0)), 0u);
		// 子 (1,0): 隣はどれも同 LOD 以下 → 0(粗い側は吸着しない)。
		EXPECT_EQ(ComputeTerrainEdgeLodDelta(terrain.params, terrain.grid, cut, terrain.Index(1, 1, 0)), 0u);
	}

	// ---- ジオモーフ規則(TerrainMorph.h) ----
	namespace
	{
		/** LOD0 グローバルサンプル格子の合成高さ(決定的ハッシュ。cook の 2:1 間引きと同じく親 = 子の偶数サンプル)。 */
		float GlobalHeight(const uint32_t gx, const uint32_t gz)
		{
			uint32_t h{ gx * 0x9E3779B1u ^ (gz + 0x7F4A7C15u) * 0x85EBCA77u };
			h ^= h >> 15;
			h *= 0xC2B2AE3Du;
			h ^= h >> 13;
			return static_cast<float>(h & 0xFFFFu) * (100.0f / 65535.0f);
		}

		TerrainMorphParams MakeMorph(const uint32_t lod, const uint32_t lodCount, const int32_t gx, const int32_t gz, const Vector3f& camera, const uint32_t edgeLodDelta = 0)
		{
			TerrainMorphParams p{};
			p.levels = lodCount - 1 - lod;
			p.lod = lod;
			p.splitDistance = 128.0f * static_cast<float>(1u << lod);
			p.edgeLodDelta = edgeLodDelta;
			p.cameraLocal = camera;
			p.spacing0 = 0.5f;
			p.sampleBaseLod0X = (static_cast<uint32_t>(gx) * 256u) << lod;
			p.sampleBaseLod0Z = (static_cast<uint32_t>(gz) * 256u) << lod;
			return p;
		}

		float Displayed(const TerrainMorphParams& p, const int32_t x, const int32_t z)
		{
			return EvaluateTerrainDisplayedHeight(p, x, z, [&](int32_t sx, int32_t sz) {
				EXPECT_GE(sx, 0); EXPECT_LE(sx, 256); EXPECT_GE(sz, 0); EXPECT_LE(sz, 256);
				return GlobalHeight(p.sampleBaseLod0X + (static_cast<uint32_t>(sx) << p.lod), p.sampleBaseLod0Z + (static_cast<uint32_t>(sz) << p.lod));
			});
		}
	}

	TEST(TerrainMorph, FactorIsOneOnCoarserEdgeAndDistanceBasedElsewhere)
	{
		const TerrainMorphParams p{ MakeMorph(0, 3, 0, 0, Vector3f{ 0.0f, 0.0f, 0.0f }, 1u << 4) };
		EXPECT_FLOAT_EQ(TerrainMorphFactor(p, 0, 256, 3, 0.0f), 1.0f);  // +X 辺の奇数点 = 吸着
		EXPECT_FLOAT_EQ(TerrainMorphFactor(p, 1, 256, 2, 0.0f), 0.0f);  // 段 1 は距離(カメラ原点から 128m < 0.6×512)
		EXPECT_FLOAT_EQ(TerrainMorphFactor(p, 0, 1, 0, 0.0f), 0.0f);    // 近傍 = 0
		// 段 0 の併合距離 256: 距離 256 で 1、0.6×256=153.6 で 0、中間で線形。
		const TerrainMorphParams q{ MakeMorph(0, 3, 0, 0, Vector3f{ -256.0f, 0.0f, 0.0f }) };
		EXPECT_FLOAT_EQ(TerrainMorphFactor(q, 0, 0, 1, 0.0f), 1.0f); // (0,1) の距離 ≈ 256
		const TerrainMorphParams r{ MakeMorph(0, 3, 0, 0, Vector3f{ -204.8f, 0.0f, 0.0f }) };
		EXPECT_NEAR(TerrainMorphFactor(r, 0, 0, 0, 0.0f), 0.5f, 1e-3f);
	}

	TEST(TerrainMorph, NoMorphReturnsRawHeightAndRootNeverMorphs)
	{
		const TerrainMorphParams near{ MakeMorph(0, 3, 0, 0, Vector3f{ 64.0f, 50.0f, 64.0f }) };
		for (int32_t z = 0; z <= 256; z += 37)
		{
			for (int32_t x = 0; x <= 256; x += 41)
			{
				EXPECT_FLOAT_EQ(Displayed(near, x, z), GlobalHeight(static_cast<uint32_t>(x), static_cast<uint32_t>(z)));
			}
		}
		const TerrainMorphParams root{ MakeMorph(2, 3, 0, 0, Vector3f{ -1.0e5f, 0.0f, 0.0f }) };
		EXPECT_EQ(root.levels, 0u);
		EXPECT_FLOAT_EQ(Displayed(root, 5, 7), GlobalHeight(5u << 2, 7u << 2));
	}

	TEST(TerrainMorph, SameLodNeighboursAgreeOnSharedEdge)
	{
		// lod0 の A(gx=0) と B(gx=1)。カメラは共有辺(x=128m)から約 228〜250m = 段 0 のモーフ帯 [153.6, 256) の中。
		const Vector3f camera{ -100.0f, 20.0f, 64.0f };
		const TerrainMorphParams a{ MakeMorph(0, 3, 0, 0, camera) };
		const TerrainMorphParams b{ MakeMorph(0, 3, 1, 0, camera) };
		bool anyMorph{ false };
		for (int32_t z = 0; z <= 256; ++z)
		{
			const float ha{ Displayed(a, 256, z) };
			const float hb{ Displayed(b, 0, z) };
			EXPECT_EQ(ha, hb) << "z=" << z; // 同じ整数格子・同じ規則 → ビット一致
			anyMorph = anyMorph || ha != GlobalHeight(256u, static_cast<uint32_t>(z));
		}
		EXPECT_TRUE(anyMorph) << "テストの前提: 共有辺でモーフが実際に起きていること";
	}

	TEST(TerrainMorph, CoarserNeighbourEdgeIsCrackFree)
	{
		// F = lod0 (gx=1,gz=0)、+X 隣 C = lod1 (gx=1,gz=0)(lod0 セル x=2..3 を覆う)。F の +X 辺は吸着(bit4)。
		// 共有辺: F(256, z) ↔ C(0, z/2)。F の奇数 z は C の辺(線分)の中点に乗る。
		const Vector3f camera{ 100.0f, 30.0f, -200.0f };
		const TerrainMorphParams f{ MakeMorph(0, 3, 1, 0, camera, 1u << 4) };
		const TerrainMorphParams c{ MakeMorph(1, 3, 1, 0, camera) };
		ASSERT_EQ(f.levels, 2u);
		ASSERT_EQ(c.levels, 1u);
		bool anyCoarseMorph{ false };
		for (int32_t z = 0; z <= 256; ++z)
		{
			const float hf{ Displayed(f, 256, z) };
			if ((z & 1) == 0)
			{
				const float hc{ Displayed(c, 0, z / 2) };
				EXPECT_EQ(hf, hc) << "even z=" << z;
				anyCoarseMorph = anyCoarseMorph || hc != GlobalHeight(512u, static_cast<uint32_t>(z));
			}
			else
			{
				const float expected{ 0.5f * (Displayed(c, 0, (z - 1) / 2) + Displayed(c, 0, (z + 1) / 2)) };
				EXPECT_NEAR(hf, expected, 1e-4f) << "odd z=" << z;
			}
		}
		EXPECT_TRUE(anyCoarseMorph) << "テストの前提: 粗い側もモーフしている(連鎖の検証になっていること)";
	}

	TEST(TerrainMorph, ChildAtMergeDistanceMatchesParentDisplayedShape)
	{
		// 子 lod0 (gx=0,gz=0) と親 lod1 (0,0)。カメラは子の全点で m_0 = 1(距離 ≥ 256)かつ親は混在(≥ 307 で動く)。
		const Vector3f camera{ -300.0f, 0.0f, 128.0f };
		const TerrainMorphParams child{ MakeMorph(0, 3, 0, 0, camera) };
		const TerrainMorphParams parent{ MakeMorph(1, 3, 0, 0, camera) };
		bool anyParentMorph{ false };
		for (int32_t z = 0; z <= 256; z += 3)
		{
			for (int32_t x = 0; x <= 256; x += 5)
			{
				const float hc{ Displayed(child, x, z) };
				float expected{};
				if ((x & 1) == 0 && (z & 1) == 0)
				{
					expected = Displayed(parent, x / 2, z / 2);
				}
				else if ((x & 1) != 0 && (z & 1) != 0)
				{
					expected = 0.5f * (Displayed(parent, (x - 1) / 2, (z - 1) / 2) + Displayed(parent, (x + 1) / 2, (z + 1) / 2));
				}
				else if ((x & 1) != 0)
				{
					expected = 0.5f * (Displayed(parent, (x - 1) / 2, z / 2) + Displayed(parent, (x + 1) / 2, z / 2));
				}
				else
				{
					expected = 0.5f * (Displayed(parent, x / 2, (z - 1) / 2) + Displayed(parent, x / 2, (z + 1) / 2));
				}
				EXPECT_NEAR(hc, expected, 1e-4f) << "x=" << x << " z=" << z;
				anyParentMorph = anyParentMorph || (((x | z) & 1) == 0 && expected != GlobalHeight(static_cast<uint32_t>(x), static_cast<uint32_t>(z)));
			}
		}
		EXPECT_TRUE(anyParentMorph) << "テストの前提: 親自身が祖父へモーフしている(子はそれを含めて一致すること)";
	}
}
