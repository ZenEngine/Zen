#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* 整形済みテキスト(UiShapedText)上のキャレット/選択/ヒットテスト。provider 非依存
	* (clusterIndices + placements + lines だけから計算する)。座標はテキスト原点相対の論理px。
	*
	* - バイト位置はコードポイント境界であること(UiAlignToCodePoint / 書記素境界は UiUnicode.h)。
	* - 合字(1 グリフ=複数バイト)の内部位置は送り幅の按分で近似する。
	* - LTR 専用(clusterIndices が単調非減少である前提)。
	*/

	/** キャレットの矩形(幅 1px)。textLength は元テキストのバイト長(末尾キャレット用)。 */
	[[nodiscard]] ZNUICORE_API UiRect UiTextCaretRect(
		const UiShapedText& shaped, uint32_t textLength, uint32_t byteOffset, float fallbackLineHeight) noexcept;

	/**
	* 点(テキスト原点相対)に最も近いキャレット位置(バイト)。行は y で選び、行内は送り幅の中点で判定。
	* テキスト外の点は最寄りの行の端へ吸着する。
	*/
	[[nodiscard]] ZNUICORE_API uint32_t UiTextHitTest(
		const UiShapedText& shaped, uint32_t textLength, Vector2f point) noexcept;

	/** [from, to) の選択矩形(行ごとに 1 つ)。from > to は入れ替える。out は Reset せず追加する。 */
	ZNUICORE_API void UiTextSelectionRects(
		const UiShapedText& shaped, uint32_t textLength, uint32_t from, uint32_t to,
		float fallbackLineHeight, TArray<UiRect>& out);

	/** byteOffset を含む行のインデックス(空なら 0)。 */
	[[nodiscard]] ZNUICORE_API uint32_t UiTextLineOfOffset(
		const UiShapedText& shaped, uint32_t textLength, uint32_t byteOffset) noexcept;
}
