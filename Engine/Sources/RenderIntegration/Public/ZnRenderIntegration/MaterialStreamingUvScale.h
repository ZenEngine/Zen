#pragma once

#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace zen
{
	/**
	* マテリアルがテクスチャを読む UV の倍率(タイリング)の逆数。テクスチャストリーミングの見積もりが、メッシュの UV 密度から出した
	* 「UV 1 単位あたりのピクセル数」に掛ける(MeshMaterialBinding::streamingTextureInvUvScales。Docs/Design/VideoMemoryBudget.md §8.5)。
	*  - 倍率 = product の定数の部分(uvScale)× パラメータの値(uvScaleParamOffset が指す、焼いたブロックの中の float。
	*    インスタンスの上書きに追従する。0xFFFFFFFF = パラメータなし)。
	*  - 4 回タイリング(倍率 4)なら 0.25 を返す = 要求は 2 段粗くなる。
	*  - 壊れた値(0・負・NaN・無限大)と範囲外のオフセットは倍率なし(1)へ倒す。極端な値は 1/64〜64 倍(6 段)で頭打ち。
	*/
	[[nodiscard]] inline float MaterialStreamingInvUvScale(const MaterialProductTexture& texture, const Span<const std::byte> block) noexcept
	{
		float uvScale{ texture.uvScale };
		if (texture.uvScaleParamOffset != 0xFFFFFFFFu)
		{
			if (static_cast<size_t>(texture.uvScaleParamOffset) + sizeof(float) > block.size())
			{
				return 1.0f;
			}
			float parameter{ 1.0f };
			std::memcpy(&parameter, block.data() + texture.uvScaleParamOffset, sizeof(parameter));
			uvScale *= std::fabs(parameter);
		}
		// NaN・無限大はビットで見る(浮動小数点の最適化で isfinite / 比較が畳まれても通さない)。
		const uint32_t bits{ std::bit_cast<uint32_t>(uvScale) };
		if ((bits & 0x7F800000u) == 0x7F800000u || (bits & 0x80000000u) != 0 || (bits & 0x7FFFFFFFu) == 0)
		{
			return 1.0f;
		}
		return 1.0f / std::clamp(uvScale, 1.0f / 64.0f, 64.0f);
	}
}
