#pragma once
#include <bit>
#include <cstdint>

namespace zen
{
	/**
	* 半透明 draw の複合ソートキー: 上位 32bit = **反転**深度バケット(昇順ソートで遠→手前)/
	* 下位 32bit = 安定 ID(量子化深度が同値の packet の順序をフレーム間で固定する。
	* RenderView::SortDrawList は std::sort = 同値順が不定のため、キー側で一意化する)。
	* viewDepth は view 空間のカメラ前方距離(非負 float のビットパターンは単調 = そのままバケットに
	* できる)。負(カメラ背後)は 0 に張り付く = 深度 0(最近)扱いで最後に描かれるだけで破綻しない
	* (背後のジオメトリは画面に出ない=順序は無意味。キーの単調性だけ保てばよい)。
	*/
	[[nodiscard]] inline uint64_t MakeTranslucentSortKey(float viewDepth, uint32_t stableId) noexcept
	{
		const float clamped{ viewDepth > 0.0f ? viewDepth : 0.0f };
		const uint32_t inverted{ static_cast<uint32_t>(~std::bit_cast<uint32_t>(clamped)) };
		return (static_cast<uint64_t>(inverted) << 32) | stableId;
	}
}
