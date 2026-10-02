#pragma once
#include "TestImage.h"
#include <ZnCore/Containers/Span.h>
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <vector>

// @thirdparty Begin - agfx
// golden の形式(.png / .hdr / .bin で描画結果・浮動小数結果・バッファ内容を照合する構成)は agfx の data/tests/golden を基にした。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
/**
* golden(正解データ)との比較。
*
* golden は Engine/Sources/RhiTests/Golden/ に置く(.png = RGBA8 画像、.hdr = Radiance RGBE の浮動小数画像、
* .bin = 生バイト列)。見つからない・読めない golden は失敗として扱う(黙って SKIP しない)。
* 一致しなかったときは実際の結果と差分画像を Saved/RhiTests/GoldenFailures/ へ書き出す。
*
*/
namespace zen::test
{
	/** RGBA8 画像の比較条件。 */
	struct ImageCompareOptions final
	{
		/** チャンネルごとの許容差(この値以下なら一致)。 */
		uint8_t channelTolerance{ 1 };
		/** 許容差を超えた画素をいくつまで許すか(ラスタライズ境界の 1 画素ずれ等)。 */
		uint32_t maxMismatchedPixels{ 0 };
		bool compareAlpha{ true };
	};

	/** 浮動小数画像(.hdr)の比較条件。RGBE は共有指数 + 8bit 仮数なので、画素の最大成分に対する相対誤差で見る。 */
	struct HdrCompareOptions final
	{
		float relativeTolerance{ 1.0f / 64.0f };
		float absoluteTolerance{ 1.0f / 256.0f };
		uint32_t maxMismatchedPixels{ 0 };
	};

	/** RGBA8 画像を golden の .png と比べる。 */
	[[nodiscard]] ::testing::AssertionResult MatchesGolden(const TestImage& actual, const char* goldenName, const ImageCompareOptions& options = {});

	/** 浮動小数画像を golden の .hdr(RGB)と比べる。アルファは比べない(RGBE はアルファを持たない)。 */
	[[nodiscard]] ::testing::AssertionResult MatchesGoldenHdr(const TestImageF& actual, const char* goldenName, const HdrCompareOptions& options = {});

	/** バイト列を golden の .bin と完全一致で比べる。 */
	[[nodiscard]] ::testing::AssertionResult MatchesGoldenBytes(zen::Span<const std::byte> actual, const char* goldenName);

	/** golden の .bin を読む(テスト側で要素型として解釈して比べる場合)。読めなければ空。 */
	[[nodiscard]] std::vector<std::byte> LoadGoldenBytes(const char* goldenName);
}
// @thirdparty End - agfx
