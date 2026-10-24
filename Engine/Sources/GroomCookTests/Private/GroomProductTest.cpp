#include <ZnGroomCook/GroomCook.h>
#include <ZnGroomCook/GroomProductWriter.h>
#include <ZnEngine/Assets/ResGroom.h>
#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnAsset/ProductBlob.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

// cook の出力 → product blob → ランタイムの ResGroom の往復(Docs/Design/StrandHair.md §2.2)。CPU だけ。
// 壊れた product をロードで拒否することも確かめる(描画側・シミュレーション側は、ロードを通った product を無検査で読む)。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] GroomCooked CookBall(const uint32_t strandCount)
		{
			ProceduralGroomDesc desc{};
			desc.strandCount = strandCount;
			desc.pointsPerStrand = 20;
			desc.curl = 0.01f;
			GroomCookSettings settings{};
			settings.seed = 42;
			settings.guideRatio = 0.05f;
			GroomCookResult result{ CookGroom(GenerateProceduralGroom(desc), settings) };
			EXPECT_TRUE(result.ok);
			return std::move(result.cooked);
		}

		[[nodiscard]] ProductStorage ToStorage(const std::vector<std::byte>& bytes)
		{
			return ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
		}

		/** blob の中の「最初のストランド」の位置(root の strands 欄から引く)。破損の注入に使う。 */
		[[nodiscard]] size_t FirstStrandOffset(const std::vector<std::byte>& blob)
		{
			GroomProduct root{};
			std::memcpy(&root, blob.data() + sizeof(ProductBlobHeader), sizeof(root));
			return root.strands.offset;
		}

		[[nodiscard]] size_t FirstClusterOffset(const std::vector<std::byte>& blob)
		{
			GroomProduct root{};
			std::memcpy(&root, blob.data() + sizeof(ProductBlobHeader), sizeof(root));
			return root.clusters.offset;
		}

		template<typename T>
		void Poke(std::vector<std::byte>& blob, const size_t offset, const T& value)
		{
			std::memcpy(blob.data() + offset, &value, sizeof(T));
		}
	}

	TEST(GroomProduct, RoundTripsThroughResGroom)
	{
		const GroomCooked cooked{ CookBall(1500) };
		const std::vector<std::byte> blob{ BuildGroomProductBlob(cooked) };

		ResGroom groom{};
		EXPECT_FALSE(groom.IsLoaded());
		ASSERT_TRUE(groom.LoadFromBlob(ToStorage(blob)));
		EXPECT_TRUE(groom.IsLoaded());

		ASSERT_EQ(groom.Strands().size(), cooked.strands.size());
		ASSERT_EQ(groom.Clusters().size(), cooked.clusters.size());
		ASSERT_EQ(groom.Guides().size(), cooked.guides.size());
		EXPECT_FLOAT_EQ(groom.MaxRadius(), cooked.maxRadius);
		EXPECT_EQ(groom.BoundsMin(), cooked.boundsMin);
		EXPECT_EQ(groom.BoundsMax(), cooked.boundsMax);

		for (uint32_t lod{ 0 }; lod < kGroomVertexLodCount; ++lod)
		{
			ASSERT_EQ(groom.Points(lod).size(), cooked.points[lod].size());
			// 点は同じ 8B の並び。
			EXPECT_EQ(std::memcmp(groom.Points(lod).data(), cooked.points[lod].data(), cooked.points[lod].size() * sizeof(GroomPackedPoint)), 0)
				<< "lod " << lod;
		}
		for (size_t i{ 0 }; i < cooked.strands.size(); ++i)
		{
			const GroomStrand& a{ cooked.strands[i] };
			const GroomProductStrand& b{ groom.Strands()[i] };
			ASSERT_EQ(a.pointOffset[0], b.pointOffset0);
			ASSERT_EQ(a.pointOffset[1], b.pointOffset1);
			ASSERT_EQ(a.pointOffset[2], b.pointOffset2);
			ASSERT_EQ(a.pointCount[0], b.pointCount0);
			ASSERT_EQ(a.pointCount[1], b.pointCount1);
			ASSERT_EQ(a.pointCount[2], b.pointCount2);
			ASSERT_EQ(a.length, b.length);
			ASSERT_EQ(a.rootU, b.rootU);
			ASSERT_EQ(a.rootV, b.rootV);
			ASSERT_EQ(a.cluster, b.cluster);
			ASSERT_EQ(a.seed, b.seed);
			ASSERT_EQ(a.guide[0], b.guide0);
			ASSERT_EQ(a.guide[1], b.guide1);
			ASSERT_EQ(a.guide[2], b.guide2);
			ASSERT_EQ(a.guideWeight[0], b.guideWeight0);
			ASSERT_EQ(a.guideWeight[1], b.guideWeight1);
			ASSERT_EQ(a.guideWeight[2], b.guideWeight2);
			ASSERT_EQ(a.group, b.group);
		}
		for (size_t i{ 0 }; i < cooked.clusters.size(); ++i)
		{
			const GroomCluster& a{ cooked.clusters[i] };
			const GroomProductCluster& b{ groom.Clusters()[i] };
			ASSERT_EQ(a.firstStrand, b.firstStrand);
			ASSERT_EQ(a.strandCount, b.strandCount);
			ASSERT_EQ(a.boundsMin, (Vector3f{ b.boundsMinX, b.boundsMinY, b.boundsMinZ }));
			ASSERT_EQ(a.boundsMax, (Vector3f{ b.boundsMaxX, b.boundsMaxY, b.boundsMaxZ }));
			ASSERT_EQ(a.rootCenter, (Vector3f{ b.rootCenterX, b.rootCenterY, b.rootCenterZ }));
			ASSERT_EQ(a.maxLength, b.maxLength);
		}
		for (size_t i{ 0 }; i < cooked.guides.size(); ++i)
		{
			ASSERT_EQ(cooked.guides[i], groom.Guides()[i]);
		}
	}

	TEST(GroomProduct, BlobIsDeterministic)
	{
		const GroomCooked cooked{ CookBall(400) };
		const std::vector<std::byte> a{ BuildGroomProductBlob(cooked) };
		const std::vector<std::byte> b{ BuildGroomProductBlob(cooked) };
		ASSERT_EQ(a.size(), b.size());
		EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size()), 0);
		// 別の cook(同じ入力)からも同じバイト列。
		const std::vector<std::byte> c{ BuildGroomProductBlob(CookBall(400)) };
		ASSERT_EQ(a.size(), c.size());
		EXPECT_EQ(std::memcmp(a.data(), c.data(), a.size()), 0);
	}

	TEST(GroomProduct, RejectsCorruptBlobs)
	{
		const std::vector<std::byte> good{ BuildGroomProductBlob(CookBall(300)) };
		{
			ResGroom groom{};
			ASSERT_TRUE(groom.LoadFromBlob(ToStorage(good))) << "壊す前は通る(テストの前提)";
		}
		const size_t strand{ FirstStrandOffset(good) };
		const size_t cluster{ FirstClusterOffset(good) };

		const auto expectRejected = [&good](const char* what, const auto& corrupt)
		{
			std::vector<std::byte> blob{ good };
			corrupt(blob);
			ResGroom groom{};
			EXPECT_FALSE(groom.LoadFromBlob(ToStorage(blob))) << what;
			EXPECT_FALSE(groom.IsLoaded()) << what;
		};

		expectRejected("magic", [](std::vector<std::byte>& blob) { blob[0] = std::byte{ 0 }; });
		expectRejected("点の範囲外", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, pointOffset0), uint32_t{ 0x7FFFFFFFu });
			});
		expectRejected("点が 2 個未満", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, pointCount2), uint8_t{ 1 });
			});
		expectRejected("粗い LOD の方が点が多い", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, pointCount1), uint8_t{ 200 });
			});
		expectRejected("クラスタ番号が並びと違う", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, cluster), uint16_t{ 0x7FFF });
			});
		expectRejected("ガイド番号が範囲外", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, guide0), uint16_t{ 0xFFFE });
			});
		expectRejected("重みの和が 255 でない", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, guideWeight0), uint8_t{ 1 });
				Poke(blob, strand + offsetof(GroomProductStrand, guideWeight1), uint8_t{ 1 });
				Poke(blob, strand + offsetof(GroomProductStrand, guideWeight2), uint8_t{ 1 });
			});
		expectRejected("長さが NaN", [strand](std::vector<std::byte>& blob)
			{
				Poke(blob, strand + offsetof(GroomProductStrand, length), std::numeric_limits<float>::quiet_NaN());
			});
		expectRejected("クラスタの範囲が重なる", [cluster](std::vector<std::byte>& blob)
			{
				Poke(blob, cluster + offsetof(GroomProductCluster, strandCount), uint32_t{ 0 });
			});
		expectRejected("クラスタの境界が無限大", [cluster](std::vector<std::byte>& blob)
			{
				Poke(blob, cluster + offsetof(GroomProductCluster, boundsMaxX), std::numeric_limits<float>::infinity());
			});
		expectRejected("最大半径が 0", [](std::vector<std::byte>& blob)
			{
				Poke(blob, sizeof(ProductBlobHeader) + offsetof(GroomProduct, maxRadius), 0.0f);
			});
		expectRejected("ストランドの span が範囲外", [](std::vector<std::byte>& blob)
			{
				Poke(blob, sizeof(ProductBlobHeader) + offsetof(GroomProduct, strands) + offsetof(ProductSpan<GroomProductStrand>, count),
					uint32_t{ 0x0FFFFFFFu });
			});
	}

	TEST(GroomProduct, FailedLoadKeepsThePreviousContent)
	{
		// 読めていた資産に壊れた blob を読ませても、「読めた状態」のまま中身が半端にならない
		// (失敗したロードは何も採用しない)。
		const std::vector<std::byte> good{ BuildGroomProductBlob(CookBall(200)) };
		ResGroom groom{};
		ASSERT_TRUE(groom.LoadFromBlob(ToStorage(good)));
		const size_t strandCount{ groom.Strands().size() };

		std::vector<std::byte> bad{ good };
		bad[0] = std::byte{ 0 };
		EXPECT_FALSE(groom.LoadFromBlob(ToStorage(bad)));
		EXPECT_TRUE(groom.IsLoaded()) << "前の内容を保つ";
		EXPECT_EQ(groom.Strands().size(), strandCount);
		EXPECT_GT(groom.MaxRadius(), 0.0f);
	}
}
