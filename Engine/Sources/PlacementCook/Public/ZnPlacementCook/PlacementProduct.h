#pragma once
// 焼き込み配置の product 形式(Docs/Design/ProceduralLandscape.md §6.4 PlacedInstanceStream)。
// 書き手 = 焼きホスト(WritePlacementProduct)、読み手 = ランタイム ResPlacedInstances。セクタ = 1 チャンク。
// 個体 16 B(描画用)+ ID テーブル(編集・台帳用。ランタイムは読まない)。
#include <ZnPlacementCook/PlacementTypes.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	inline constexpr uint32_t kPlacementInvalidChunk{ 0xFFFFFFFFu };
	inline constexpr uint32_t kPlacementInvalidIndex{ 0xFFFFFFFFu };

	/** 個体 16 B(§6.4)。位置 = セクタ相対固定小数(u16 / 65535 × 128 m、y = minY + u16 / 65535 × rangeY)。 */
	ZNSTRUCT(Product)
	struct PlacedInstanceProduct final
	{
		ZNPROPERTY(Field = 1) uint8_t type{ 0 };       // PlacementTypeRecord index
		ZNPROPERTY(Field = 2) uint8_t flags{ 0 };      // PlacedInstanceFlags
		ZNPROPERTY(Field = 3) uint16_t px{ 0 };
		ZNPROPERTY(Field = 4) uint16_t py{ 0 };
		ZNPROPERTY(Field = 5) uint16_t pz{ 0 };
		ZNPROPERTY(Field = 6) uint16_t scaleHalf{ 0 }; // 一様スケール f16
		ZNPROPERTY(Field = 7) uint16_t seed{ 0 };
		ZNPROPERTY(Field = 8) uint32_t rotation{ 0 };  // smallest-three
	};
	static_assert(sizeof(PlacedInstanceProduct) == 16);

	/** ID テーブル要素(§6.4。別チャンク。viability は編集表示用)。 */
	ZNSTRUCT(Product)
	struct PlacedInstanceIdProduct final
	{
		ZNPROPERTY(Field = 1) uint64_t candidateId{ 0 };
		ZNPROPERTY(Field = 2) uint32_t parentIndex{ kPlacementInvalidIndex }; // 同セクタ内 index
		ZNPROPERTY(Field = 3) uint16_t layerIndex{ 0 };
		ZNPROPERTY(Field = 4) uint16_t viability{ 0 };
	};
	static_assert(sizeof(PlacedInstanceIdProduct) == 16);

	/**
	* 焼き専用の厳密レコード(§6.1 差分再焼き用。別チャンク。ランタイムは読まない)。
	* 固定小数のまま持つので、前回結果から相 A の最終集合を**バイト同一**で復元できる(量子化した 16B からは戻せない)。
	*/
	ZNSTRUCT(Product)
	struct PlacedInstanceExactProduct final
	{
		ZNPROPERTY(Field = 1) uint64_t parentId{ 0 };
		ZNPROPERTY(Field = 2) int32_t x{ 0 }; // Fixed(地形原点基準 m)
		ZNPROPERTY(Field = 3) int32_t y{ 0 };
		ZNPROPERTY(Field = 4) int32_t z{ 0 };
		ZNPROPERTY(Field = 5) int32_t scale{ 0 };
		ZNPROPERTY(Field = 6) uint32_t speciesIndex{ 0 };
		ZNPROPERTY(Field = 7) uint8_t depth{ 0 };
		ZNPROPERTY(Field = 8) uint8_t reserved0{ 0 };
		ZNPROPERTY(Field = 9) uint16_t reserved1{ 0 };
	};
	static_assert(sizeof(PlacedInstanceExactProduct) == 32);

	/** 型テーブル(meshGuid → index)。 */
	ZNSTRUCT(Product)
	struct PlacementTypeRecord final
	{
		ZNPROPERTY(Field = 1) Guid meshGuid{};
		ZNPROPERTY(Field = 2) uint32_t layerIndex{ 0 };
		ZNPROPERTY(Field = 3) uint32_t speciesIndex{ 0 };
		ZNPROPERTY(Field = 4) uint32_t flags{ 0 }; // bit0 essential / bit1 collision(Static)/ bit2 entity(Prefab)
		ZNPROPERTY(Field = 5) uint32_t reserved{ 0 };
	};

	ZNSTRUCT(Product)
	struct PlacementSectorRecord final
	{
		ZNPROPERTY(Field = 1) int32_t sectorX{ 0 };
		ZNPROPERTY(Field = 2) int32_t sectorZ{ 0 };
		ZNPROPERTY(Field = 3) uint32_t instanceChunk{ kPlacementInvalidChunk }; // bulk: PlacedInstanceProduct × count
		ZNPROPERTY(Field = 4) uint32_t idChunk{ kPlacementInvalidChunk };       // bulk: PlacedInstanceIdProduct × count
		ZNPROPERTY(Field = 5) uint32_t instanceCount{ 0 };
		ZNPROPERTY(Field = 6) float minY{ 0.0f };
		ZNPROPERTY(Field = 7) float rangeY{ 0.0f };
		ZNPROPERTY(Field = 8) float boundsMinX{ 0.0f };
		ZNPROPERTY(Field = 9) float boundsMinY{ 0.0f };
		ZNPROPERTY(Field = 10) float boundsMinZ{ 0.0f };
		ZNPROPERTY(Field = 11) float boundsMaxX{ 0.0f };
		ZNPROPERTY(Field = 12) float boundsMaxY{ 0.0f };
		ZNPROPERTY(Field = 13) float boundsMaxZ{ 0.0f };
		ZNPROPERTY(Field = 14) uint32_t inputHashLow{ 0 };
		ZNPROPERTY(Field = 15) uint32_t inputHashHigh{ 0 };
		ZNPROPERTY(Field = 16) uint32_t exactChunk{ kPlacementInvalidChunk }; // bulk: PlacedInstanceExactProduct × count(焼き専用)
	};

	/** product root。 */
	ZNSTRUCT(Product)
	struct PlacementProduct final
	{
		ZNPROPERTY(Field = 1) float originX{ 0.0f }; // 地形原点(セクタ (0,0) の (−x,−z) 角)
		ZNPROPERTY(Field = 2) float originY{ 0.0f };
		ZNPROPERTY(Field = 3) float originZ{ 0.0f };
		ZNPROPERTY(Field = 4) float sectorSize{ 128.0f };
		ZNPROPERTY(Field = 5) uint32_t sectorsX{ 0 };
		ZNPROPERTY(Field = 6) uint32_t sectorsZ{ 0 };
		ZNPROPERTY(Field = 7) ProductSpan<PlacementTypeRecord> types{};
		ZNPROPERTY(Field = 8) ProductSpan<PlacementSectorRecord> sectors{};
		ZNPROPERTY(Field = 9) Guid terrainGuid{};
		ZNPROPERTY(Field = 10) uint32_t seed{ 0 };
		ZNPROPERTY(Field = 11) uint32_t layerCount{ 0 };
	};

	struct PlacementBakeResult;

	/** 書き出し結果(封筒/bulk の書き込みは呼び手 = 焼きホスト)。 */
	struct PlacementProductBuild final
	{
		std::vector<std::byte> blob{};
		std::vector<std::vector<std::byte>> bulks{}; // chunk index 順
	};

	/** 焼き結果 → product(個体は (layerIndex, candidateId) 順 = 決定的)。 */
	[[nodiscard]] PlacementProductBuild WritePlacementProduct(
		const PlacementBakeResult& result, Span<const PlacementLayerDesc> layers, const Guid& terrainGuid,
		float originX, float originY, float originZ, uint32_t seed);

	/**
	* product → 焼き結果(差分再焼きの「前回結果」。ID/厳密チャンクが要る)。readChunk(context, chunkIndex, outBytes) で bulk を引く。
	* 厳密チャンクが無いセクタは復元できず false(全体再焼きへ倒す)。
	*/
	using PlacementChunkReader = bool (*)(void* context, uint32_t chunkIndex, std::vector<std::byte>& outBytes);
	[[nodiscard]] bool DecodePlacementProductResult(const PlacementProduct& root, Span<const PlacementSectorRecord> sectors,
		Span<const PlacementTypeRecord> types, PlacementChunkReader readChunk, void* context, PlacementBakeResult& out);

	/** 個体の位置を復元(ランタイム/テスト用)。 */
	struct PlacedInstanceDecoded final
	{
		float x{ 0.0f }, y{ 0.0f }, z{ 0.0f }; // 地形原点基準 m
		float scale{ 1.0f };
	};
	[[nodiscard]] PlacedInstanceDecoded DecodePlacedInstance(const PlacementSectorRecord& sector, const PlacedInstanceProduct& instance, float sectorSize) noexcept;
	/** f16 ビット列 → float。 */
	[[nodiscard]] float HalfBitsToFloat(uint16_t bits) noexcept;
}
