#include "Translucency/TranslucentSortKey.h"

#include <cstdint>
#include <gtest/gtest.h>

namespace zen::test
{
	namespace
	{
		// 昇順ソート(RenderView::SortDrawList)で**遠→手前**になること。
		TEST(TranslucentSortKeyTest, FartherSortsFirst)
		{
			const uint64_t far_{ MakeTranslucentSortKey(100.0f, 0) };
			const uint64_t mid{ MakeTranslucentSortKey(10.0f, 0) };
			const uint64_t near_{ MakeTranslucentSortKey(0.5f, 0) };
			EXPECT_LT(far_, mid);
			EXPECT_LT(mid, near_);
		}

		// 同深度は安定 ID が下位 32bit で順序を一意化する(std::sort の同値順不定への対策)。
		TEST(TranslucentSortKeyTest, StableIdBreaksTies)
		{
			const uint64_t a{ MakeTranslucentSortKey(5.0f, 1) };
			const uint64_t b{ MakeTranslucentSortKey(5.0f, 2) };
			EXPECT_LT(a, b);
			EXPECT_EQ(a >> 32, b >> 32); // 深度バケットは同一
		}

		// カメラ背後(負の深度)は 0 に張り付く = 深度 0(最近)と同じキー = 最後に描かれる。
		// 背後は画面に出ないので順序は無意味 — キーの単調性(遠いほど小さい)だけを保証する。
		TEST(TranslucentSortKeyTest, NegativeDepthClampsToNearest)
		{
			const uint64_t behind{ MakeTranslucentSortKey(-3.0f, 0) };
			const uint64_t zero{ MakeTranslucentSortKey(0.0f, 0) };
			const uint64_t front{ MakeTranslucentSortKey(0.001f, 0) };
			EXPECT_EQ(behind, zero);
			EXPECT_GT(behind, front); // 深度 0 は 0.001 より手前 = キーはより大きい(後に描く)
		}
	}
}
