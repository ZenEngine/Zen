#pragma once
// viability 式の CPU 決定実装(Docs/Design/ProceduralLandscape.md §5.3)。焼きの正本。
// 同じ命令列を GPU(Slang: Passes/PlacementViability.slang)も評価するが一致は要求しない(表示・実行時専用)。
// 整数/固定小数のみ。WorldData 読みは整数テクセルの固定小数双一次(PlacementGeometry.h)。
#include <ZnPlacementCook/PlacementTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	/** 1 候補の評価入力。 */
	struct PlacementViabilityContext final
	{
		const PlacementWorldDataView* worldData{ nullptr };
		Fixed x{ 0 };              // 地形原点基準 m
		Fixed z{ 0 };
		Fixed parentDistance{ 0 }; // m(根 = 0)
		Fixed biomeWeight{ kFixedOne };
		uint32_t noiseSeed{ 0 };
	};

	/** 評価(0..65535)。命令列が空 = 1(65535)。不正命令(レジスタ範囲外等)は 0。 */
	[[nodiscard]] uint16_t EvaluatePlacementViability(const PlacementViabilityProgram& program, const PlacementViabilityContext& ctx) noexcept;

	/** 命令列の静的検証(レジスタ index・曲線範囲・Output の有無)。 */
	[[nodiscard]] bool ValidatePlacementViabilityProgram(const PlacementViabilityProgram& program) noexcept;

	/** 命令列のハッシュ(入力ハッシュ = dirty 判定用)。 */
	[[nodiscard]] uint64_t HashPlacementViabilityProgram(const PlacementViabilityProgram& program) noexcept;

	/**
	* 組み込みプリセット(§5.3「傾斜 × 高度 × 密度ペイント」= 現行 FoliageScatterComponent 相当)。
	* slope は度(Q16.16)、height は m、densityLayer = Paint 層(Count = 無し)。falloff = 境界の smoothstep 幅(同じ単位)。
	*/
	[[nodiscard]] PlacementViabilityProgram BuildPresetPlacementViability(
		Fixed slopeMinDeg, Fixed slopeMaxDeg, Fixed slopeFalloffDeg,
		Fixed heightMin, Fixed heightMax, Fixed heightFalloff,
		PlacementWorldDataLayer densityLayer);

	/** プリセット式のパラメータ(エディタ/焼きホストが float から量子化して渡す)。 */
	struct PlacementPresetParams final
	{
		Fixed slopeMinDeg{ 0 };
		Fixed slopeMaxDeg{ FixedFromInt(35) };
		Fixed slopeFalloffDeg{ FixedFromInt(5) };
		Fixed heightMin{ FixedFromInt(-10000) };
		Fixed heightMax{ FixedFromInt(10000) };
		Fixed heightFalloff{ FixedFromInt(1) };
		PlacementWorldDataLayer densityLayer{ PlacementWorldDataLayer::Count };
	};
	[[nodiscard]] PlacementViabilityProgram BuildPresetPlacementViability(const PlacementPresetParams& params);
}
