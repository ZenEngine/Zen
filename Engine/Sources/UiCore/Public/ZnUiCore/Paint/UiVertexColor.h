#pragma once

#include <ZnCore/Math/Color.h>

#include <bit>
#include <cstdint>

namespace zen::ui
{
	/**
	* UI の色の規約(UE の Slate と同じ形):
	* - 保存・編集・補間は **LinearColor(リニア)**。エンジンの他の色と同じ型なので、エディタも同じ色ピッカーになる。
	*   既定値やデザイン上の値(HEX 等)は LinearColor::FromSrgb で sRGB から作る。
	* - 頂点色は **sRGB の 8bit**(8bit にはリニアを保持する精度が無い)。変換は描画の記録時に 1 回だけ。
	* - 合成は sRGB 変換なしのバックバッファ上 = **ガンマ空間**(Figma/Photoshop/Web と同じ見え方)。
	*/
	[[nodiscard]] inline uint32_t ToVertexColor(const LinearColor& color) noexcept
	{
		// Color のメモリ配置は R,G,B,A(R が最下位バイト)= DrawList の頂点カラーの詰め方と同じ。
		return std::bit_cast<uint32_t>(color.ToSrgbColor());
	}
}
