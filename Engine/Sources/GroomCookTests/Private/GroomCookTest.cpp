#include <ZnGroomCook/GroomCook.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>
#include <vector>

// ストランドの髪の cook(Docs/Design/StrandHair.md §2.2)。決定的な CPU 処理だけ。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] GroomSource MakeBall(const uint32_t strandCount, const float curl = 0.01f, const uint64_t seed = 7)
		{
			ProceduralGroomDesc desc{};
			desc.strandCount = strandCount;
			desc.pointsPerStrand = 24;
			desc.curl = curl;
			desc.seed = seed;
			return GenerateProceduralGroom(desc);
		}

		[[nodiscard]] GroomCookSettings DefaultSettings()
		{
			GroomCookSettings settings{};
			settings.seed = 42;
			return settings;
		}

		/** 点 p から折れ線までの距離。 */
		[[nodiscard]] float DistanceToPolyline(const Vector3f& p, const Span<const Vector3f> line)
		{
			float best{ std::numeric_limits<float>::max() };
			for (size_t i{ 1 }; i < line.size(); ++i)
			{
				const Vector3f ab{ line[i] - line[i - 1] };
				const float lengthSquared{ ab.LengthSquared() };
				const float t{ lengthSquared > 0.0f ? std::clamp(Vector3f::Dot(p - line[i - 1], ab) / lengthSquared, 0.0f, 1.0f) : 0.0f };
				best = (std::min)(best, Vector3f::Distance(p, line[i - 1] + ab * t));
			}
			return best;
		}

		/** cook 済みのストランドの点(指定の LOD)を元の位置へ戻す。 */
		[[nodiscard]] std::vector<Vector3f> UnpackStrand(const GroomCooked& cooked, const uint32_t strandIndex, const uint32_t lod)
		{
			const GroomStrand& strand{ cooked.strands[strandIndex] };
			const GroomCluster& cluster{ cooked.clusters[strand.cluster] };
			std::vector<Vector3f> points{};
			for (uint32_t i{ 0 }; i < strand.pointCount[lod]; ++i)
			{
				points.push_back(UnpackGroomPosition(cooked.points[lod][strand.pointOffset[lod] + i], cluster));
			}
			return points;
		}

		template<typename T>
		[[nodiscard]] bool SameBytes(const std::vector<T>& a, const std::vector<T>& b)
		{
			return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
		}
	}

	//---------------------------------------------------------------------------------------------
	// 手続き生成
	//---------------------------------------------------------------------------------------------

	TEST(GroomProcedural, GeneratesRequestedStrandsRootedOnTheSphere)
	{
		ProceduralGroomDesc desc{};
		desc.strandCount = 200;
		desc.pointsPerStrand = 12;
		desc.sphereRadius = 0.1f;
		const GroomSource source{ GenerateProceduralGroom(desc) };
		ASSERT_EQ(source.strands.size(), 200u);
		ASSERT_EQ(source.positions.size(), 200u * 12u);
		ASSERT_EQ(source.radii.size(), source.positions.size());
		for (const GroomSourceStrand& strand : source.strands)
		{
			EXPECT_EQ(strand.pointCount, 12u);
			EXPECT_NEAR(source.positions[strand.firstPoint].Length(), 0.1f, 1e-5f) << "根は球面上";
			EXPECT_GT(source.radii[strand.firstPoint], source.radii[strand.firstPoint + 11]) << "根より先が細い";
			EXPECT_GE(strand.rootU, 0.0f);
			EXPECT_LE(strand.rootU, 1.0f);
		}
	}

	TEST(GroomProcedural, SameSeedSameResult_AndStrandShapeDoesNotDependOnCount)
	{
		const GroomSource a{ MakeBall(100) };
		const GroomSource b{ MakeBall(100) };
		EXPECT_TRUE(SameBytes(a.positions, b.positions));

		// 本数を増やしても、同じ番号のストランドは同じ形(ストランドごとの派生ストリーム)。
		const GroomSource more{ MakeBall(300) };
		for (size_t i{ 0 }; i < a.positions.size(); ++i)
		{
			ASSERT_EQ(a.positions[i], more.positions[i]);
		}
		// 種を変えると変わる。
		const GroomSource other{ MakeBall(100, 0.01f, 8) };
		EXPECT_FALSE(SameBytes(a.positions, other.positions));
	}

	//---------------------------------------------------------------------------------------------
	// 頂点 LOD(寄与順)
	//---------------------------------------------------------------------------------------------

	TEST(GroomRank, StraightLineNeedsOnlyItsEndpoints)
	{
		std::vector<Vector3f> line{};
		for (uint32_t i{ 0 }; i < 10; ++i)
		{
			line.push_back(Vector3f{ static_cast<float>(i), 0.0f, 0.0f });
		}
		std::vector<uint32_t> order{};
		std::vector<float> errors{};
		RankStrandPoints(Span<const Vector3f>{ line.data(), line.size() }, order, errors);
		ASSERT_GE(order.size(), 2u);
		EXPECT_EQ(order[0], 0u);
		EXPECT_EQ(order[1], 9u);
		EXPECT_NEAR(errors[1], 0.0f, 1e-6f) << "まっすぐな毛は両端だけで誤差 0";
	}

	TEST(GroomRank, ErrorsNeverIncrease_AndFarthestPointComesFirst)
	{
		// 山形: 真ん中の頂点が最も寄与が大きい。
		const std::vector<Vector3f> line{
			Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 0.2f, 0.0f }, Vector3f{ 2.0f, 1.0f, 0.0f },
			Vector3f{ 3.0f, 0.2f, 0.0f }, Vector3f{ 4.0f, 0.0f, 0.0f } };
		std::vector<uint32_t> order{};
		std::vector<float> errors{};
		RankStrandPoints(Span<const Vector3f>{ line.data(), line.size() }, order, errors);
		ASSERT_EQ(order.size(), 5u);
		EXPECT_EQ(order[2], 2u) << "両端の次は、弦から最も遠い点";
		for (size_t i{ 2 }; i < errors.size(); ++i)
		{
			EXPECT_LE(errors[i], errors[i - 1] + 1e-6f) << "点を足して誤差が増えない";
		}
		EXPECT_NEAR(errors.back(), 0.0f, 1e-6f) << "全点を使えば誤差 0";
		// 全ての番号が 1 回ずつ出る。
		const std::set<uint32_t> unique(order.begin(), order.end());
		EXPECT_EQ(unique.size(), 5u);
	}

	//---------------------------------------------------------------------------------------------
	// cook
	//---------------------------------------------------------------------------------------------

	TEST(GroomCook, RejectsInvalidInput)
	{
		const GroomCookSettings settings{ DefaultSettings() };
		EXPECT_FALSE(CookGroom(GroomSource{}, settings).ok) << "空";

		GroomSource onePoint{ MakeBall(4) };
		onePoint.strands[0].pointCount = 1;
		EXPECT_FALSE(CookGroom(onePoint, settings).ok) << "点が 2 個未満";

		GroomSource outOfRange{ MakeBall(4) };
		outOfRange.strands[3].pointCount = 1000;
		EXPECT_FALSE(CookGroom(outOfRange, settings).ok) << "範囲外";

		GroomSource nan{ MakeBall(4) };
		nan.positions[5] = Vector3f{ std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
		EXPECT_FALSE(CookGroom(nan, settings).ok) << "NaN";

		GroomSource zeroRadius{ MakeBall(4) };
		std::fill(zeroRadius.radii.begin(), zeroRadius.radii.end(), 0.0f);
		EXPECT_FALSE(CookGroom(zeroRadius, settings).ok) << "幅が無い";

		GroomSource mismatched{ MakeBall(4) };
		mismatched.radii.pop_back();
		const GroomCookResult result{ CookGroom(mismatched, settings) };
		EXPECT_FALSE(result.ok);
		EXPECT_FALSE(result.error.IsEmpty()) << "理由を返す(黙って失敗しない)";
	}

	TEST(GroomCook, RejectsGroomsOverThePointBudget)
	{
		// 400 万点を超える入力は cook エラー(実行時に初めて分かる予算超過を作らない)。
		// 許容誤差 0 にして間引かせない: 70000 本 × 64 点 = 448 万点。
		ProceduralGroomDesc desc{};
		desc.strandCount = 70000;
		desc.pointsPerStrand = 64;
		desc.curl = 0.01f;
		GroomCookSettings settings{ DefaultSettings() };
		settings.lod0Tolerance = 0.0f;
		const GroomCookResult result{ CookGroom(GenerateProceduralGroom(desc), settings) };
		EXPECT_FALSE(result.ok);
	}

	TEST(GroomCook, IsDeterministic)
	{
		const GroomSource source{ MakeBall(2000) };
		const GroomCookResult a{ CookGroom(source, DefaultSettings()) };
		const GroomCookResult b{ CookGroom(source, DefaultSettings()) };
		ASSERT_TRUE(a.ok);
		ASSERT_TRUE(b.ok);
		for (uint32_t lod{ 0 }; lod < kGroomVertexLodCount; ++lod)
		{
			EXPECT_TRUE(SameBytes(a.cooked.points[lod], b.cooked.points[lod])) << "lod " << lod;
		}
		EXPECT_TRUE(SameBytes(a.cooked.strands, b.cooked.strands));
		EXPECT_TRUE(SameBytes(a.cooked.guides, b.cooked.guides));

		// 種を変えると並びが変わる(中身の集合は同じ)。
		GroomCookSettings other{ DefaultSettings() };
		other.seed = 43;
		const GroomCookResult c{ CookGroom(source, other) };
		ASSERT_TRUE(c.ok);
		EXPECT_FALSE(SameBytes(a.cooked.strands, c.cooked.strands));
		EXPECT_EQ(a.cooked.strands.size(), c.cooked.strands.size());
	}

	TEST(GroomCook, VertexLodsAreNestedAndWithinTolerance)
	{
		const GroomSource source{ MakeBall(300, 0.02f) };
		GroomCookSettings settings{ DefaultSettings() };
		settings.lod0Tolerance = 0.0005f;
		const GroomCookResult result{ CookGroom(source, settings) };
		ASSERT_TRUE(result.ok);
		const GroomCooked& cooked{ result.cooked };

		for (uint32_t strandIndex{ 0 }; strandIndex < static_cast<uint32_t>(cooked.strands.size()); ++strandIndex)
		{
			const GroomStrand& strand{ cooked.strands[strandIndex] };
			// 点数: 段が粗いほど少なく、どの段も 2 点以上。
			EXPECT_GE(strand.pointCount[2], 2);
			EXPECT_LE(strand.pointCount[2], strand.pointCount[1]);
			EXPECT_LE(strand.pointCount[1], strand.pointCount[0]);
			EXPECT_LE(strand.pointCount[0], kGroomMaxPointsPerStrand);

			const std::vector<Vector3f> lod0{ UnpackStrand(cooked, strandIndex, 0) };
			const GroomCluster& cluster{ cooked.clusters[strand.cluster] };
			const Vector3f extent{ cluster.boundsMax - cluster.boundsMin };
			const float quantum{ (std::max)({ extent.GetX(), extent.GetY(), extent.GetZ() }) / 65535.0f };
			for (uint32_t lod{ 1 }; lod < kGroomVertexLodCount; ++lod)
			{
				// 粗い段の点は細かい段の点の部分集合 = LOD0 の折れ線の上にある(量子化の 1 目盛り以内)。
				for (const Vector3f& p : UnpackStrand(cooked, strandIndex, lod))
				{
					EXPECT_LE(DistanceToPolyline(p, Span<const Vector3f>{ lod0.data(), lod0.size() }), quantum * 2.0f);
				}
				// 両端(根と先)はどの段にも残る。
				const std::vector<Vector3f> coarse{ UnpackStrand(cooked, strandIndex, lod) };
				EXPECT_LE(Vector3f::Distance(coarse.front(), lod0.front()), quantum * 2.0f);
				EXPECT_LE(Vector3f::Distance(coarse.back(), lod0.back()), quantum * 2.0f);
			}
		}
	}

	TEST(GroomCook, StraightHairCollapsesToFewPoints_CurlyHairKeepsMore)
	{
		// 曲率で間引く: まっすぐな毛は両端の 2 点になり、巻いた毛は点が残る。
		ProceduralGroomDesc straightDesc{};
		straightDesc.strandCount = 50;
		straightDesc.pointsPerStrand = 24;
		straightDesc.curl = 0.0f;
		straightDesc.gravity = 0.0f;
		const GroomCookResult straight{ CookGroom(GenerateProceduralGroom(straightDesc), DefaultSettings()) };
		ASSERT_TRUE(straight.ok);
		for (const GroomStrand& strand : straight.cooked.strands)
		{
			EXPECT_EQ(strand.pointCount[0], 2) << "まっすぐな毛は 2 点";
		}

		ProceduralGroomDesc curlyDesc{ straightDesc };
		curlyDesc.curl = 0.02f;
		const GroomCookResult curly{ CookGroom(GenerateProceduralGroom(curlyDesc), DefaultSettings()) };
		ASSERT_TRUE(curly.ok);
		for (const GroomStrand& strand : curly.cooked.strands)
		{
			EXPECT_GT(strand.pointCount[0], 8) << "巻いた毛は点が残る";
		}
		EXPECT_GT(curly.cooked.points[0].size(), straight.cooked.points[0].size());

		// 緩く曲がった毛(垂れだけ)は、その中間: 元の 24 点より減るが 2 点より多い。
		ProceduralGroomDesc bentDesc{ straightDesc };
		bentDesc.gravity = 0.5f;
		const GroomCookResult bent{ CookGroom(GenerateProceduralGroom(bentDesc), DefaultSettings()) };
		ASSERT_TRUE(bent.ok);
		for (const GroomStrand& strand : bent.cooked.strands)
		{
			EXPECT_GT(strand.pointCount[0], 2);
			EXPECT_LT(strand.pointCount[0], 24);
		}
	}

	TEST(GroomCook, Lod0StaysCloseToTheSourceCurve)
	{
		// ソースの全点が、LOD0 の折れ線から「許容誤差 + 量子化の 1 目盛り」以内にある。
		ProceduralGroomDesc desc{};
		desc.strandCount = 64;
		desc.pointsPerStrand = 48;
		desc.curl = 0.02f;
		const GroomSource source{ GenerateProceduralGroom(desc) };
		GroomCookSettings settings{ DefaultSettings() };
		settings.lod0Tolerance = 0.0005f;
		settings.targetStrandsPerCluster = 1000; // 1 クラスタ = 並べ替えの影響を消して、根で対応を取る
		const GroomCookResult result{ CookGroom(source, settings) };
		ASSERT_TRUE(result.ok);
		const GroomCooked& cooked{ result.cooked };

		for (uint32_t strandIndex{ 0 }; strandIndex < static_cast<uint32_t>(cooked.strands.size()); ++strandIndex)
		{
			const std::vector<Vector3f> lod0{ UnpackStrand(cooked, strandIndex, 0) };
			const GroomCluster& cluster{ cooked.clusters[cooked.strands[strandIndex].cluster] };
			const Vector3f extent{ cluster.boundsMax - cluster.boundsMin };
			const float quantum{ (std::max)({ extent.GetX(), extent.GetY(), extent.GetZ() }) / 65535.0f };
			// 根が一致するソースのストランドを探す。
			const GroomSourceStrand* match{ nullptr };
			for (const GroomSourceStrand& candidate : source.strands)
			{
				if (Vector3f::Distance(source.positions[candidate.firstPoint], lod0.front()) <= quantum * 2.0f)
				{
					match = &candidate;
					break;
				}
			}
			ASSERT_NE(match, nullptr);
			for (uint32_t p{ 0 }; p < match->pointCount; ++p)
			{
				EXPECT_LE(DistanceToPolyline(source.positions[match->firstPoint + p], Span<const Vector3f>{ lod0.data(), lod0.size() }),
					settings.lod0Tolerance + quantum * 2.0f);
			}
		}
	}

	TEST(GroomCook, QuantizationRoundTripsUAndRadius)
	{
		const GroomSource source{ MakeBall(100) };
		const GroomCookResult result{ CookGroom(source, DefaultSettings()) };
		ASSERT_TRUE(result.ok);
		const GroomCooked& cooked{ result.cooked };
		EXPECT_GT(cooked.maxRadius, 0.0f);
		for (const GroomStrand& strand : cooked.strands)
		{
			for (uint32_t lod{ 0 }; lod < kGroomVertexLodCount; ++lod)
			{
				const GroomPackedPoint& root{ cooked.points[lod][strand.pointOffset[lod]] };
				const GroomPackedPoint& tip{ cooked.points[lod][strand.pointOffset[lod] + strand.pointCount[lod] - 1] };
				EXPECT_EQ(root.u, 0) << "根の u = 0";
				EXPECT_EQ(tip.u, 255) << "先の u = 1";
				EXPECT_GT(UnpackGroomRadius(root, cooked.maxRadius), UnpackGroomRadius(tip, cooked.maxRadius));
				// u は根から先へ単調に増える。
				for (uint32_t i{ 1 }; i < strand.pointCount[lod]; ++i)
				{
					EXPECT_GE(cooked.points[lod][strand.pointOffset[lod] + i].u, cooked.points[lod][strand.pointOffset[lod] + i - 1].u);
				}
			}
			EXPECT_GT(strand.length, 0.0f);
		}
	}

	TEST(GroomCook, ClustersPartitionTheStrandsContiguously)
	{
		const GroomSource source{ MakeBall(5000) };
		GroomCookSettings settings{ DefaultSettings() };
		settings.targetStrandsPerCluster = 128;
		const GroomCookResult result{ CookGroom(source, settings) };
		ASSERT_TRUE(result.ok);
		const GroomCooked& cooked{ result.cooked };
		ASSERT_EQ(cooked.strands.size(), 5000u);
		EXPECT_GT(cooked.clusters.size(), 1u);

		uint32_t expectedFirst{ 0 };
		for (uint32_t clusterIndex{ 0 }; clusterIndex < static_cast<uint32_t>(cooked.clusters.size()); ++clusterIndex)
		{
			const GroomCluster& cluster{ cooked.clusters[clusterIndex] };
			EXPECT_EQ(cluster.firstStrand, expectedFirst) << "クラスタは隙間なく並ぶ";
			EXPECT_GT(cluster.strandCount, 0u);
			expectedFirst += cluster.strandCount;
			for (uint32_t i{ 0 }; i < cluster.strandCount; ++i)
			{
				const GroomStrand& strand{ cooked.strands[cluster.firstStrand + i] };
				EXPECT_EQ(strand.cluster, clusterIndex);
				EXPECT_LE(strand.length, cluster.maxLength + 1e-6f);
			}
			// 境界箱はグルーム全体の境界箱の中。
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				EXPECT_GE(cluster.boundsMin[axis], cooked.boundsMin[axis]);
				EXPECT_LE(cluster.boundsMax[axis], cooked.boundsMax[axis]);
			}
		}
		EXPECT_EQ(expectedFirst, 5000u) << "全ストランドがどれかのクラスタに属する";
	}

	TEST(GroomCook, PrefixOfAClusterIsAnEvenSubsample)
	{
		// 「先頭 k% を描く」が一様な間引きになること: 1 クラスタにまとめた毛玉で、先頭 25% の根の重心が全体の重心(≈ 原点)に近く、
		// 上下どちらかの半球に偏らない。
		const GroomSource source{ MakeBall(4000) };
		GroomCookSettings settings{ DefaultSettings() };
		settings.targetStrandsPerCluster = 100000; // 1 クラスタ
		const GroomCookResult result{ CookGroom(source, settings) };
		ASSERT_TRUE(result.ok);
		const GroomCooked& cooked{ result.cooked };
		ASSERT_EQ(cooked.clusters.size(), 1u);

		const uint32_t prefix{ 1000 };
		Vector3f sum{ 0.0f };
		uint32_t upper{ 0 };
		for (uint32_t i{ 0 }; i < prefix; ++i)
		{
			const Vector3f root{ UnpackStrand(cooked, i, 0).front() };
			sum += root;
			upper += root.GetY() > 0.0f ? 1u : 0u;
		}
		const Vector3f centroid{ sum / static_cast<float>(prefix) };
		EXPECT_LT(centroid.Length(), 0.1f * 0.15f) << "先頭 25% の根の重心が球の中心に近い(半径 0.1 の 15% 以内)";
		EXPECT_GT(upper, prefix * 4 / 10);
		EXPECT_LT(upper, prefix * 6 / 10);
	}

	TEST(GroomCook, GuidesAndWeights)
	{
		const GroomSource source{ MakeBall(3000) };
		GroomCookSettings settings{ DefaultSettings() };
		settings.guideRatio = 0.05f;
		const GroomCookResult result{ CookGroom(source, settings) };
		ASSERT_TRUE(result.ok);
		const GroomCooked& cooked{ result.cooked };

		// ガイドの本数: 全体のおよそ 5%(クラスタごとに 1 本以上)。
		EXPECT_GE(cooked.guides.size(), cooked.clusters.size());
		EXPECT_NEAR(static_cast<float>(cooked.guides.size()) / 3000.0f, 0.05f, 0.02f);
		for (const uint32_t guideStrand : cooked.guides)
		{
			ASSERT_LT(guideStrand, cooked.strands.size());
		}

		for (uint32_t strandIndex{ 0 }; strandIndex < static_cast<uint32_t>(cooked.strands.size()); ++strandIndex)
		{
			const GroomStrand& strand{ cooked.strands[strandIndex] };
			uint32_t weightSum{ 0 };
			for (uint32_t k{ 0 }; k < kGroomGuidesPerStrand; ++k)
			{
				if (strand.guide[k] == kGroomNoGuide)
				{
					EXPECT_EQ(strand.guideWeight[k], 0) << "無いガイドに重みを付けない";
					continue;
				}
				ASSERT_LT(strand.guide[k], cooked.guides.size());
				// ガイドは同じクラスタの中から選ぶ。
				EXPECT_EQ(cooked.strands[cooked.guides[strand.guide[k]]].cluster, strand.cluster);
				weightSum += strand.guideWeight[k];
			}
			EXPECT_EQ(weightSum, 255u) << "重みの和 = 255";
			EXPECT_NE(strand.guide[0], kGroomNoGuide) << "どのストランドも少なくとも 1 本のガイドに従う";
		}
		// ガイド自身は自分に 100% 従う。
		for (uint32_t g{ 0 }; g < static_cast<uint32_t>(cooked.guides.size()); ++g)
		{
			const GroomStrand& guide{ cooked.strands[cooked.guides[g]] };
			EXPECT_EQ(guide.guide[0], g);
			EXPECT_EQ(guide.guideWeight[0], 255);
		}
	}

	TEST(GroomCook, StrandSeedFollowsTheSourceStrandNotTheOrdering)
	{
		// ストランドの乱数は「ソースの何番目の毛か」で決まる。クラスタの切り方を変えて並びが変わっても、同じ毛は同じ値。
		const GroomSource source{ MakeBall(500) };
		GroomCookSettings coarse{ DefaultSettings() };
		coarse.targetStrandsPerCluster = 100000;
		GroomCookSettings fine{ DefaultSettings() };
		fine.targetStrandsPerCluster = 32;
		const GroomCookResult a{ CookGroom(source, coarse) };
		const GroomCookResult b{ CookGroom(source, fine) };
		ASSERT_TRUE(a.ok);
		ASSERT_TRUE(b.ok);
		// 根の UV(ソース由来で毛ごとにほぼ一意)を鍵にして突き合わせる。
		uint32_t compared{ 0 };
		for (const GroomStrand& sa : a.cooked.strands)
		{
			for (const GroomStrand& sb : b.cooked.strands)
			{
				if (sa.rootU == sb.rootU && sa.rootV == sb.rootV)
				{
					EXPECT_EQ(sa.seed, sb.seed);
					++compared;
					break;
				}
			}
		}
		EXPECT_EQ(compared, 500u);
	}
}
