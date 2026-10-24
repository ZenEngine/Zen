#include <ZnPlacementCook/PlacementHash.h>

// ヘッダ完結(constexpr)。翻訳単位はコンパイル検証のため。
namespace zen
{
	static_assert(PlacementMix64(0) != 0);
	static_assert(MakePlacementCandidateId(Guid{}, 1, 0, 0, 0, 0) != 0);
	static_assert(PlacementRandomFixed01(1, 0) >= 0 && PlacementRandomFixed01(1, 0) < kFixedOne);
}
