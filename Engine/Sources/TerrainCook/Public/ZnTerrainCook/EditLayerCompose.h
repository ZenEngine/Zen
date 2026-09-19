#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstdint>

/**
* 地形 編集レイヤースタックの合成(Docs/Design/ProceduralLandscape.md §3.1/§3.2)。純関数・I/O なし。
* 入力 = ベース(取り込みハイトマップ float m / マテリアル ID u8)+ 層列(順序 = 適用順・下から上)。
* 出力 = 最終高さ(float m)/ 最終 ID(u8)。cook(Zen-TerrainCooker)とエディタ実機の GPU プレビュー CS
* (Passes/TerrainEditLayerCompose.slang)が同じ規則を使い、量子化後にバイト一致する契約(TerrainCookTests が固定)。
*
* 規則(決定的・順序依存):
*  - 高さ: h = base + Σ_{visible} heightAlpha × heightUnit × delta(int16)。加算は層順に逐次(float32・FMA なし)。
*    負の heightAlpha = 減算。ベースが穴(FLT_MAX)なら穴のまま。
*  - ID: id = base(無ければ 0)。層順に、materialWeight/255 × weightAlpha ≥ 0.5 のテクセルで id = 層の ID。
*    (重み R8 は将来の多層ブレンド用にそのまま product へ渡せるよう u8 のまま扱う)
*  - visible=false の層は寄与しない。locked は編集の可否だけで合成には影響しない。
*/
namespace zen
{
	enum class TerrainEditLayerKind : uint32_t
	{
		Paint = 0,      // ブラシで書く唯一の層
		Splines = 1,    // 手続き(手描き不可)
		Patches = 2,    // 手続き(手描き不可)
		Procedural = 3, // 侵食/外部ツール(手描き不可)
	};

	/** 合成入力 1 層(配列は全て width×height 行優先。nullptr = その成分の寄与なし)。 */
	struct TerrainEditLayerInput final
	{
		bool visible{ true };
		float heightAlpha{ 1.0f };  // −1..1
		float weightAlpha{ 1.0f };  // 0..1
		float heightUnit{ 0.01f };  // int16 1 単位 = m(既定 1 cm、±327 m)
		const int16_t* heightDelta{ nullptr };
		const uint8_t* materialId{ nullptr };
		const uint8_t* materialWeight{ nullptr }; // nullptr で materialId あり = 全テクセル 255
	};

	inline constexpr float kTerrainEditLayerDefaultHeightUnit{ 0.01f };
	inline constexpr uint8_t kTerrainEditLayerWeightThreshold{ 128 }; // weight × alpha がこれ以上で ID 置換

	/** 1 テクセルの高さ合成(GPU CS と同じ式。テストと CS の参照)。 */
	[[nodiscard]] float ComposeTerrainEditLayerHeight(float baseHeight, Span<const TerrainEditLayerInput> layers, size_t texelIndex) noexcept;
	/** 1 テクセルの ID 合成。 */
	[[nodiscard]] uint8_t ComposeTerrainEditLayerMaterialId(uint8_t baseId, Span<const TerrainEditLayerInput> layers, size_t texelIndex) noexcept;

	/**
	* 全体合成。outHeights / outIds は nullptr 可(その出力を省略)。baseIds nullptr = 全 0。
	* outHeights は baseHeights と同じ配列でもよい(in-place)。
	*/
	void ComposeTerrainEditLayers(
		const float* baseHeights, const uint8_t* baseIds, uint32_t width, uint32_t height,
		Span<const TerrainEditLayerInput> layers, float* outHeights, uint8_t* outIds);

	/** 矩形 [x0,x1)×[z0,z1) だけ合成(ブラシの dirty 更新。全体合成とバイト一致する契約)。 */
	void ComposeTerrainEditLayersRect(
		const float* baseHeights, const uint8_t* baseIds, uint32_t width, uint32_t height,
		Span<const TerrainEditLayerInput> layers, uint32_t x0, uint32_t z0, uint32_t x1, uint32_t z1,
		float* outHeights, uint8_t* outIds);
}
