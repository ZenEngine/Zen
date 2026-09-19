#pragma once
// 配置 viability 式(ProceduralLandscape.md §5.3)の GPU バックエンド用パック。
// PlacementViabilityProgram(CPU 決定実装の命令列)を ZnShaders.Placement.Viability の PlacementInstrGpu(24B)へ 1:1 で写す。
// GPU 側は同じ Q16.16 整数演算で評価する(RendererTests PlacementViabilityGpuTest が CPU とビット一致を固定)。
#include <ZnRenderer/RendererApi.h>
#include <ZnPlacementCook/PlacementTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/** GPU 命令(Slang PlacementInstrGpu と 1:1)。opDstAB = op | dst<<8 | a<<16 | b<<24、cLayer = c | layer<<8。 */
	struct PlacementInstrGpu final
	{
		uint32_t opDstAB{ 0 };
		uint32_t cLayer{ 0 };
		int32_t p0{ 0 };
		int32_t p1{ 0 };
		int32_t p2{ 0 };
		int32_t p3{ 0 };
	};
	static_assert(sizeof(PlacementInstrGpu) == 24);
	inline constexpr uint32_t kPlacementInstrGpuStride{ 24 };

	[[nodiscard]] ZNRENDERER_API PlacementInstrGpu PackPlacementInstr(const PlacementInstr& instr) noexcept;
	/** 命令列を GPU 形式へ(curvePoints はそのまま int32 列として別バッファに置く)。 */
	[[nodiscard]] ZNRENDERER_API std::vector<PlacementInstrGpu> PackPlacementProgram(const PlacementViabilityProgram& program);
}
