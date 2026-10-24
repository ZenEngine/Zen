#pragma once
// 焼き込み配置の乱数 = 整数ハッシュのみ(Docs/Design/ProceduralLandscape.md §6.2「乱数」「候補 ID」)。
// スレッド id・時刻・呼び出し順を混ぜない。候補 ID は (layerGuid, latticeVersion, originSector, cellIndex, attempt, parentId) の
// 関数で永続(§6.5)。
#include <ZnPlacementCook/FixedPoint.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>

namespace zen
{
	/** 64bit ミキサ(splitmix64 の finalizer)。 */
	[[nodiscard]] constexpr uint64_t PlacementMix64(uint64_t v) noexcept
	{
		v += 0x9E3779B97F4A7C15ull;
		v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ull;
		v = (v ^ (v >> 27)) * 0x94D049BB133111EBull;
		return v ^ (v >> 31);
	}
	[[nodiscard]] constexpr uint64_t PlacementHashCombine(uint64_t seed, uint64_t v) noexcept
	{
		return PlacementMix64(seed ^ (v + 0x9E3779B97F4A7C15ull + (seed << 6) + (seed >> 2)));
	}

	/** 候補 ID(§6.5)。parentId = 0 は根。 */
	[[nodiscard]] constexpr uint64_t MakePlacementCandidateId(
		const Guid& layerGuid, uint32_t latticeVersion, uint32_t originSector, uint32_t cellIndex,
		uint32_t attempt, uint64_t parentId) noexcept
	{
		uint64_t h{ PlacementHashCombine(layerGuid.low, layerGuid.high) };
		h = PlacementHashCombine(h, latticeVersion);
		h = PlacementHashCombine(h, originSector);
		h = PlacementHashCombine(h, cellIndex);
		h = PlacementHashCombine(h, attempt);
		h = PlacementHashCombine(h, parentId);
		return h == 0 ? 1 : h; // 0 は「根(親なし)」の番兵
	}

	/** 候補 ID と salt から 32bit。 */
	[[nodiscard]] constexpr uint32_t PlacementRandomU32(uint64_t id, uint32_t salt) noexcept
	{
		return static_cast<uint32_t>(PlacementHashCombine(id, salt) >> 32);
	}
	/** [0, 1) の Q16.16。 */
	[[nodiscard]] constexpr Fixed PlacementRandomFixed01(uint64_t id, uint32_t salt) noexcept
	{
		return static_cast<Fixed>(PlacementRandomU32(id, salt) >> 16);
	}
	/** [lo, hi] の Q16.16。 */
	[[nodiscard]] constexpr Fixed PlacementRandomFixedRange(uint64_t id, uint32_t salt, Fixed lo, Fixed hi) noexcept
	{
		return FixedLerp(lo, hi, PlacementRandomFixed01(id, salt));
	}

	/**
	* 値ノイズ(格子ハッシュ + 固定小数 smoothstep 双一次)。x, z = 格子単位(Q16.16)。戻り値 0..1。
	* 超越関数を使わない(§5.3 決定実装の演算規則)。
	*/
	[[nodiscard]] constexpr Fixed PlacementValueNoise(Fixed x, Fixed z, uint32_t seed) noexcept
	{
		const int32_t ix{ FixedFloor(x) }, iz{ FixedFloor(z) };
		const Fixed fx{ FixedSmoothstep(FixedFrac(x)) }, fz{ FixedSmoothstep(FixedFrac(z)) };
		const auto lattice{ [seed](int32_t gx, int32_t gz) constexpr -> Fixed {
			uint64_t h{ PlacementHashCombine(seed, static_cast<uint32_t>(gx)) };
			h = PlacementHashCombine(h, static_cast<uint32_t>(gz));
			return static_cast<Fixed>((h >> 48) & 0xFFFF); // 0..65535 ≈ [0,1)
		} };
		const Fixed n00{ lattice(ix, iz) }, n10{ lattice(ix + 1, iz) };
		const Fixed n01{ lattice(ix, iz + 1) }, n11{ lattice(ix + 1, iz + 1) };
		return FixedLerp(FixedLerp(n00, n10, fx), FixedLerp(n01, n11, fx), fz);
	}
}
