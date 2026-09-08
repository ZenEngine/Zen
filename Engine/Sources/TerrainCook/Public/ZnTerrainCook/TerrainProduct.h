#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTerrainAssetTypeId(単一真実)
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	/** 地形の固定仕様(Docs/Design/TerrainResearch.md §5 / Cyllista 同値)。 */
	inline constexpr uint32_t kTerrainSamplesPerNode{ 257 };    // 頂点=テクセル。境界は隣と共有
	inline constexpr uint32_t kTerrainQuadsPerNode{ 256 };      // kTerrainSamplesPerNode - 1
	inline constexpr float kTerrainSampleSpacingMeters{ 0.5f }; // LOD0 のサンプル間隔
	inline constexpr float kTerrainSectorSizeMeters{ 128.0f };  // LOD0 ノード = 1 セクタ
	inline constexpr uint32_t kTerrainLodCount{ 5 };            // 128/256/512/1k/2k
	inline constexpr uint32_t kTerrainMaxLayers{ 16 }; // 地表合成(TerrainSurfaceComposite.md)で 4 → 16
	inline constexpr uint32_t kTerrainInvalidChunk{ 0xFFFFFFFFu };
	inline constexpr uint32_t kTerrainInvalidNode{ 0xFFFFFFFFu };

	/**
	* quadtree ノード 1 個(全 LOD 段を平坦格納。lod=0 が 128m セクタ、lod=4 が 2km ルート)。
	* 高さは全ノード共通の offset/scale で R16_UNORM 量子化(h = heightOffset + u16/65535 * heightScale)。
	*/
	ZNSTRUCT(Product)
	struct TerrainNodeRecord final
	{
		ZNPROPERTY(Field = 1) uint32_t lod{ 0 };
		/** この LOD 段でのノード格子座標(ノード辺長 = 128m << lod)。 */
		ZNPROPERTY(Field = 2) int32_t gridX{ 0 };
		ZNPROPERTY(Field = 3) int32_t gridZ{ 0 };
		/** ノード内の実高さ範囲(m)。カリング球/量子化ヘッダ用。 */
		ZNPROPERTY(Field = 4) float minHeight{ 0.0f };
		ZNPROPERTY(Field = 5) float maxHeight{ 0.0f };
		/** bulk: 257² × u16(R16_UNORM、行優先 z 外側)。 */
		ZNPROPERTY(Field = 6) uint32_t heightChunk{ 0 };
		/** bulk: 257² × u8 マテリアル ID。kTerrainInvalidChunk = 無し(全 0)。 */
		ZNPROPERTY(Field = 7) uint32_t materialChunk{ kTerrainInvalidChunk };
		/**
		* 子 (2x+dx, 2z+dz) の record index = childBase + dz * gridW(lod-1) + dx(gridW(l) = ceil(sectorsX / 2^l))。
		* 子が格子外(2x+dx >= gridW(lod-1) 等)の象限は存在しない。kTerrainInvalidNode = 葉(lod 0)。
		*/
		ZNPROPERTY(Field = 8) uint32_t childBase{ kTerrainInvalidNode };
	};

	/** 地表マテリアル層(≤16)。テクスチャは Texture2D アセット Guid(bridge が bindless index 化)。 */
	ZNSTRUCT(Product)
	struct TerrainLayerRecord final
	{
		ZNPROPERTY(Field = 1) Guid albedo{};
		ZNPROPERTY(Field = 2) Guid normal{};
		ZNPROPERTY(Field = 3) Guid arm{}; // AO/Roughness/Metallic パック(A = height blend 用高さ)
		ZNPROPERTY(Field = 4) float tilingMeters{ 4.0f };
		ZNPROPERTY(Field = 5) float heightBlendSharpness{ 0.2f };
		// 被覆ルール(TerrainSurfaceComposite.md §2.3。段階 A では口だけ = 既定 strength 0 で無効)。
		// 傾斜 [start, end] 度・高度 [start, end] m の範囲で層を自動的に重ねる。strength = 手塗り ID に対する強さ(0..1)。
		ZNPROPERTY(Field = 6) float coverageSlopeStartDeg{ 0.0f };
		ZNPROPERTY(Field = 7) float coverageSlopeEndDeg{ 90.0f };
		ZNPROPERTY(Field = 8) float coverageHeightStart{ 0.0f };
		ZNPROPERTY(Field = 9) float coverageHeightEnd{ 0.0f };
		ZNPROPERTY(Field = 10) float coverageStrength{ 0.0f };
	};

	/**
	* 地形 product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手 = native cooker(WriteTerrainProduct=ProductBlobBuilder)、読み手 = ResTerrain(ProductView)。
	* 高さ/マテリアル ID/物理高さは blob に埋めず bulk チャンク参照。
	*/
	ZNSTRUCT(Product)
	struct TerrainProduct final
	{
		/** ワールド原点(LOD0 セクタ (0,0) の (-x,-z) 角。float=±8km 前提)。 */
		ZNPROPERTY(Field = 1) float originX{ 0.0f };
		ZNPROPERTY(Field = 2) float originY{ 0.0f };
		ZNPROPERTY(Field = 3) float originZ{ 0.0f };
		ZNPROPERTY(Field = 4) float sampleSpacing{ kTerrainSampleSpacingMeters };
		ZNPROPERTY(Field = 5) uint32_t samplesPerNode{ kTerrainSamplesPerNode };
		ZNPROPERTY(Field = 6) float heightOffset{ 0.0f };
		ZNPROPERTY(Field = 7) float heightScale{ 1.0f };
		/** LOD0 セクタ個数。 */
		ZNPROPERTY(Field = 8) uint32_t sectorsX{ 0 };
		ZNPROPERTY(Field = 9) uint32_t sectorsZ{ 0 };
		ZNPROPERTY(Field = 10) uint32_t lodCount{ kTerrainLodCount };
		/** ノード列(粗→細。ルート(最上位 LOD)が先頭から rootCount 個)。 */
		ZNPROPERTY(Field = 11) ProductSpan<TerrainNodeRecord> nodes{};
		ZNPROPERTY(Field = 12) ProductSpan<TerrainLayerRecord> layers{};
		/** bulk: LOD0 全セクタ連結 float32 257²(セクタ順 z 外側 x 内側。Jolt 直渡し。穴=FLT_MAX)。 */
		ZNPROPERTY(Field = 13) uint32_t physicsChunk{ kTerrainInvalidChunk };
		ZNPROPERTY(Field = 14) uint32_t rootCount{ 0 };
	};

	/** cooker が組み立てる書き出し入力。bulkChunks[i] が record の *Chunk 行番号に対応する。 */
	struct TerrainProductWriteDesc final
	{
		TerrainProduct root{};
		Span<const TerrainNodeRecord> nodes{};
		Span<const TerrainLayerRecord> layers{};
		Span<const Span<const std::byte>> bulkChunks{};
	};

	/** 地形 product .znasset を書き出す(native cooker 用)。root.nodes/layers は本関数が埋める。 */
	[[nodiscard]] bool WriteTerrainProduct(const char8_t* path, const Guid& assetGuid, const TerrainProductWriteDesc& desc);
}
