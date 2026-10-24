#include <ZnEngine/Assets/PlacedSectorDiff.h>
#include <gtest/gtest.h>

// 焼き込み配置の差分反映(ProceduralLandscape.md §13.17.1)のセクタ同一性と差分(純関数)。
namespace zen
{
	TEST(PlacedSectorDiffTest, SignatureMixesOnlyTypesPresentInSector)
	{
		const uint64_t sigs[]{ 11, 22, 33 };
		const Span<const uint64_t> types{ sigs, 3 };
		const uint64_t mask01{ PlacedTypeBit(0) | PlacedTypeBit(1) };
		const uint64_t a{ PlacedSectorSignatureOf(100, mask01, 7, types) };
		// セクタに現れない型(2)の署名が変わっても、そのセクタの署名は変わらない(= 作り直さない)。
		const uint64_t sigs2[]{ 11, 22, 99 };
		EXPECT_EQ(a, PlacedSectorSignatureOf(100, mask01, 7, Span<const uint64_t>{ sigs2, 3 }));
		// 現れる型の署名(メッシュ / マテリアルの世代を含む)が変われば変わる。
		const uint64_t sigs3[]{ 11, 23, 33 };
		EXPECT_NE(a, PlacedSectorSignatureOf(100, mask01, 7, Span<const uint64_t>{ sigs3, 3 }));
		// 結果ハッシュ / salt(平行移動等)が変われば変わる。
		EXPECT_NE(a, PlacedSectorSignatureOf(101, mask01, 7, types));
		EXPECT_NE(a, PlacedSectorSignatureOf(100, mask01, 8, types));
	}

	TEST(PlacedSectorDiffTest, TypeBitFoldsHighIndices)
	{
		EXPECT_EQ(PlacedTypeBit(0), 1ull);
		EXPECT_EQ(PlacedTypeBit(62), 1ull << 62);
		EXPECT_EQ(PlacedTypeBit(63), 1ull << 63);
		EXPECT_EQ(PlacedTypeBit(200), 1ull << 63);
		EXPECT_NE(PlacedSectorKey(1, 2), PlacedSectorKey(2, 1));
		EXPECT_NE(PlacedSectorKey(-1, 0), PlacedSectorKey(0, -1));
	}

	TEST(PlacedSectorDiffTest, DiffReportsChangedAndRemovedSorted)
	{
		const std::unordered_map<uint64_t, uint64_t> previous{ { 1, 10 }, { 2, 20 }, { 3, 30 } };
		const std::unordered_map<uint64_t, uint64_t> next{ { 1, 10 }, { 2, 21 }, { 4, 40 } };
		const PlacedSectorDelta delta{ DiffPlacedSectors(previous, next) };
		EXPECT_EQ(delta.changed, (std::vector<uint64_t>{ 2, 4 }));
		EXPECT_EQ(delta.removed, (std::vector<uint64_t>{ 3 }));
		EXPECT_TRUE(DiffPlacedSectors(previous, previous).Empty());
	}
}
