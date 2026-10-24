#pragma once
// オーバーライド台帳(Docs/Design/ProceduralLandscape.md §6.5)のバイナリ表現。レベル所有(エディタは JSON 拡張ブロブで持ち、
// 焼きホストへ渡すときにこの形へ落とす)。'PLOV' + version + count + PlacementOverrideRecord × count(すべて LE POD)。
#include <ZnPlacementCook/PlacementTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	inline constexpr uint32_t kPlacementOverridesMagic{ 0x564F4C50u }; // 'PLOV'
	inline constexpr uint32_t kPlacementOverridesVersion{ 1 };

	/** 固定長レコード(48 B)。 */
	struct PlacementOverrideRecord final
	{
		uint64_t candidateId{ 0 };
		uint8_t op{ 0 };            // PlacementOverrideOp
		uint8_t reserved0{ 0 };
		uint16_t seed{ 0 };
		uint32_t layerIndex{ 0 };
		uint32_t speciesIndex{ 0 };
		int32_t currentSectorX{ 0 };
		int32_t currentSectorZ{ 0 };
		int32_t x{ 0 };             // Fixed
		int32_t y{ 0 };
		int32_t z{ 0 };
		int32_t scale{ kFixedOne }; // Fixed
		uint32_t rotation{ 0 };
	};
	static_assert(sizeof(PlacementOverrideRecord) == 48);

	[[nodiscard]] std::vector<std::byte> WritePlacementOverrides(Span<const PlacementOverride> overrides);
	[[nodiscard]] bool ReadPlacementOverrides(Span<const std::byte> bytes, std::vector<PlacementOverride>& out);
	[[nodiscard]] PlacementOverrideRecord ToPlacementOverrideRecord(const PlacementOverride& o) noexcept;
	[[nodiscard]] PlacementOverride FromPlacementOverrideRecord(const PlacementOverrideRecord& r) noexcept;
}
