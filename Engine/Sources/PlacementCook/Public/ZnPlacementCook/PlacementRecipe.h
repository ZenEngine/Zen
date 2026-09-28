#pragma once
// 焼きレシピ('PLRC')= エディタ(C# ZenEditor.Placement)が BiomeAsset/PlacementLayer/PlacementGraph を cook して
// 焼きホストへ渡す配置レイヤー列のバイナリ。C# 書き手と本リーダーはバイト単位で同じレイアウト(LE・詰め物は明示)。
//
// 'PLRC' u32 / version u32(=2。1 も読む = biomeLayer なし・BiomeId 層固定)/ layerCount u32、以降レイヤーごとに:
//   Guid 16B(low u64, high u64)/ latticeVersion u32 / tier u8 / essential u8 / footprintLog2 u8 / biomeId u8
//   density i32(Q16.16)/ exclusionGroup u16 / biomeLayer u8(v2。v1 は pad)/ pad u8 / priorityRadius i32 / priority i32
//   speciesCount u32 + 種ごと { meshGuid 16B, weight i32, collider u8, pad×3, colliderRadius i32, colliderHalfHeight i32, sizeMin i32, sizeMax i32 }(40B)
//   rules { alignToNormal i32, yaw u8, collision u8, attempts u8, pad u8, scaleMin i32, scaleMax i32, sink i32, maxProtrusion i32, slopeLimitTan i32 }(28B)
//   budget { maxPerSector u32, qualityTier u8, pad×3 }(8B)
//   childCount u32 + 子レイヤー index u32[] / childCountPerParent u8 / pad×3 / childOffsetMax i32 / rootPatchRadius i32 / rootPatchHeight i32
//   instrCount u32 + 命令 { op u8, dst u8, a u8, b u8, c u8, layer u8, pad u16, p0..p3 i32 }(24B)×n
//   curvePointCount u32 + i32[]
#include <ZnPlacementCook/PlacementTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	inline constexpr uint32_t kPlacementRecipeMagic{ 0x43524C50u }; // 'PLRC'
	inline constexpr uint32_t kPlacementRecipeVersion{ 2 };

	[[nodiscard]] bool ReadPlacementRecipe(Span<const std::byte> bytes, std::vector<PlacementLayerDesc>& out);
	[[nodiscard]] std::vector<std::byte> WritePlacementRecipe(Span<const PlacementLayerDesc> layers);
}
