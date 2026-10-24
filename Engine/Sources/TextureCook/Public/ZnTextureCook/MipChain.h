#pragma once

// 2D テクスチャの mip チェーン生成(cook 純関数。Foliage.md M2)。
// - 平均(2x2 ボックス)。sRGB テクスチャは線形で平均して戻す(sRGB 空間の平均は暗くなる)。
// - **アルファカバレッジ保存**: 各 mip で「alpha >= しきい値」のテクセル比率が mip0 と一致するよう
//   alpha を一様スケールする(ヒストグラム法と同値の二分探索)。通常の平均だと細い葉・鎖・髪は
//   mip を下るほどしきい値を割って消える。
// 出典の考え方: coverage-preserving mipmaps(Castaño 2010 のブログ記事で広まった手法)。実装は独自。
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	enum class MipGenMode : uint8_t
	{
		None = 0,                   // mip0 のみ
		Average = 1,                // 2x2 ボックス平均
		PreserveAlphaCoverage = 2,  // 平均 + alpha カバレッジ保存
	};

	struct MipLevelRgba8 final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<uint8_t> pixels{}; // RGBA8 密パック(width*height*4)
	};

	struct MipChainOptions final
	{
		MipGenMode mode{ MipGenMode::Average };
		bool srgb{ false };               // RGB を線形空間で平均する(alpha は常に線形)
		float coverageThreshold{ 0.5f };  // PreserveAlphaCoverage のしきい値(0..1)
		bool renormalizeRgbAsNormal{ false }; // 法線マップ: 平均後に xyz を単位化(z は正側)
	};

	/** 1 mip 下の寸法(最小 1)。 */
	[[nodiscard]] constexpr uint32_t NextMipExtent(uint32_t extent) noexcept { return extent > 1u ? extent / 2u : 1u; }

	/** 1x1 になるまでの段数(mip0 を含む)。 */
	[[nodiscard]] uint32_t MipChainLength(uint32_t width, uint32_t height) noexcept;

	/**
	* 「alpha >= threshold」のテクセル比率(0..1)。scale は alpha に掛けてから比較する(カバレッジ保存の探索用)。
	*/
	[[nodiscard]] float AlphaCoverageRgba8(
		Span<const uint8_t> rgba, uint32_t width, uint32_t height, float threshold, float scale = 1.0f) noexcept;

	/**
	* alpha に掛けるスケール s(0.5..16)を二分探索し、カバレッジが targetCoverage に最も近づく値を返す。
	* 単調(s を上げるとカバレッジは非減少)なので二分探索で十分。
	*/
	[[nodiscard]] float SolveAlphaCoverageScale(
		Span<const uint8_t> rgba, uint32_t width, uint32_t height, float threshold, float targetCoverage) noexcept;

	/**
	* mip チェーンを生成する。先頭要素は mip0 のコピー。mode=None は mip0 だけ。
	* 入力は RGBA8 密パック(width*height*4)。
	*/
	[[nodiscard]] std::vector<MipLevelRgba8> BuildMipChainRgba8(
		Span<const uint8_t> rgba, uint32_t width, uint32_t height, const MipChainOptions& options);

	struct MipLevelRgba32F final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<float> pixels{}; // RGBA32F 密パック(width*height*4 要素)
	};

	/**
	* HDR(float)ソースの mip チェーン。2x2 ボックス平均のみ(値はリニアなので sRGB 変換もカバレッジ保存も
	* 概念が合わない)。奇数辺は端を複製する = RGBA8 版と同じ規約。
	*/
	[[nodiscard]] std::vector<MipLevelRgba32F> BuildMipChainRgba32f(
		Span<const float> rgba, uint32_t width, uint32_t height, MipGenMode mode);
}
