#pragma once

#include <ZnCore/Containers/StringView.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstddef>
#include <cstdint>

namespace zen::ui
{
	/**
	* UTF-8 / Unicode の最小ユーティリティ(テキスト編集・折返しの土台)。
	* ICU は入れない: 必要なのは「不正列に強いデコード」「書記素の境界(UAX#29 の実用部分集合)」
	* 「折返し機会(空白・CJK)」の 3 つだけで、いずれも表引きで足りる。
	*/

	inline constexpr uint32_t kUiReplacementCharacter{ 0xFFFDu };

	/**
	* 1 コードポイントをデコードして offset を進める。不正列は U+FFFD として 1 バイト進める
	* (無限ループしない・落ちない)。offset >= Len なら 0 を返し進めない。
	*/
	[[nodiscard]] ZNUICORE_API uint32_t UiDecodeUtf8(StringView text, std::size_t& offset) noexcept;

	/** コードポイントを UTF-8 へ(out は 4 バイト以上)。書いたバイト数を返す(不正値は U+FFFD)。 */
	ZNUICORE_API std::size_t UiEncodeUtf8(uint32_t codePoint, char8_t* out) noexcept;

	/** 単語構成文字(英数字・下線・CJK 以外の文字)。単語移動/ダブルクリック選択の単位。 */
	[[nodiscard]] ZNUICORE_API bool UiIsWordChar(uint32_t codePoint) noexcept;

	/** offset のコードポイントの先頭バイト位置(継続バイトの途中なら手前へ戻す)。 */
	[[nodiscard]] ZNUICORE_API std::size_t UiAlignToCodePoint(StringView text, std::size_t offset) noexcept;

	/**
	* 書記素クラスタの境界移動(キャレット移動の単位)。結合文字・異体字セレクタ・ZWJ 連結・
	* 絵文字修飾子・地域指示記号ペア・CR LF・かな濁点(U+3099/309A)を 1 単位として扱う。
	* 戻り値は境界のバイト位置。末尾/先頭で止まる。
	*/
	[[nodiscard]] ZNUICORE_API std::size_t UiNextGraphemeBoundary(StringView text, std::size_t offset) noexcept;
	[[nodiscard]] ZNUICORE_API std::size_t UiPrevGraphemeBoundary(StringView text, std::size_t offset) noexcept;

	/** 空白(折返しで行末に残してよい・幅超過の判定から除外する)か。 */
	[[nodiscard]] ZNUICORE_API bool UiIsWhitespace(uint32_t codePoint) noexcept;

	/** CJK(漢字・かな・ハングル・全角形)か。任意の文字間で折り返してよい系。 */
	[[nodiscard]] ZNUICORE_API bool UiIsCjk(uint32_t codePoint) noexcept;

	/** 行頭に置けない文字(句読点・閉じ括弧・長音・小書きかな等。禁則の実用部分集合)。 */
	[[nodiscard]] ZNUICORE_API bool UiIsNoLineStart(uint32_t codePoint) noexcept;

	/** 行末に置けない文字(開き括弧等)。 */
	[[nodiscard]] ZNUICORE_API bool UiIsNoLineEnd(uint32_t codePoint) noexcept;

	/**
	* previous と current の間で折り返してよいか。
	* 空白の後・CJK の前後(禁則を除く)で true。ラテン文字の連なりの中は false(単語単位)。
	*/
	[[nodiscard]] ZNUICORE_API bool UiIsLineBreakOpportunity(uint32_t previous, uint32_t current) noexcept;
}
