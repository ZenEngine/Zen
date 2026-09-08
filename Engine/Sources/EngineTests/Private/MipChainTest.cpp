// テクスチャ cook の mip チェーン(Foliage.md M2): 寸法列 / sRGB 平均 / アルファカバレッジ保存。
#include <gtest/gtest.h>

#include <ZnTextureCook/MipChain.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace zen;

namespace
{
	// 細い縦線(芯 1px = 255、両脇 1px = 96、間隔 8px)の alpha。実テクスチャ同様に縁がぼけている
	// (均一値だとカバレッジが階段関数になり、どのスケールでも目標に届かない退化ケースになる)。
	// 通常の平均では mip を下るほどしきい値 0.5 を割って消える。
	std::vector<uint8_t> MakeThinLines(uint32_t width, uint32_t height)
	{
		std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4u, 255u);
		for (uint32_t y = 0; y < height; ++y)
		{
			for (uint32_t x = 0; x < width; ++x)
			{
				const uint32_t phase{ x % 8u };
				const uint8_t alpha{ phase == 0u ? uint8_t{ 255 } : (phase == 1u || phase == 7u) ? uint8_t{ 96 } : uint8_t{ 0 } };
				rgba[(static_cast<size_t>(y) * width + x) * 4u + 3u] = alpha;
			}
		}
		return rgba;
	}
}

TEST(MipChainTest, LengthAndExtentsFollowHalvingDownToOne)
{
	EXPECT_EQ(MipChainLength(1, 1), 1u);
	EXPECT_EQ(MipChainLength(256, 256), 9u);
	EXPECT_EQ(MipChainLength(257, 100), 9u); // 257→128→64→32→16→8→4→2→1

	std::vector<uint8_t> rgba(257u * 100u * 4u, 128u);
	const std::vector<MipLevelRgba8> chain{ BuildMipChainRgba8(
		Span<const uint8_t>{ rgba.data(), rgba.size() }, 257, 100, MipChainOptions{ .mode = MipGenMode::Average }) };
	ASSERT_EQ(chain.size(), 9u);
	EXPECT_EQ(chain[1].width, 128u);
	EXPECT_EQ(chain[1].height, 50u);
	EXPECT_EQ(chain.back().width, 1u);
	EXPECT_EQ(chain.back().height, 1u);
	EXPECT_EQ(chain.back().pixels.size(), 4u);
}

TEST(MipChainTest, SrgbAverageIsBrighterThanNaiveByteAverage)
{
	// 黒白市松を sRGB として平均すると線形 0.5 = sRGB 188 付近になる(素の 8bit 平均は 128 = 暗すぎ)。
	std::vector<uint8_t> rgba(4u * 4u * 4u, 255u);
	for (uint32_t i = 0; i < 16u; ++i)
	{
		const uint8_t v{ ((i % 4u) + (i / 4u)) % 2u == 0u ? uint8_t{ 255 } : uint8_t{ 0 } };
		rgba[i * 4u + 0] = v; rgba[i * 4u + 1] = v; rgba[i * 4u + 2] = v;
	}
	const std::vector<MipLevelRgba8> srgbChain{ BuildMipChainRgba8(
		Span<const uint8_t>{ rgba.data(), rgba.size() }, 4, 4, MipChainOptions{ .mode = MipGenMode::Average, .srgb = true }) };
	const std::vector<MipLevelRgba8> linearChain{ BuildMipChainRgba8(
		Span<const uint8_t>{ rgba.data(), rgba.size() }, 4, 4, MipChainOptions{ .mode = MipGenMode::Average, .srgb = false }) };
	ASSERT_EQ(srgbChain.size(), 3u);
	EXPECT_NEAR(static_cast<int>(srgbChain[1].pixels[0]), 188, 2);
	EXPECT_NEAR(static_cast<int>(linearChain[1].pixels[0]), 128, 1);
	EXPECT_EQ(srgbChain[1].pixels[3], 255u); // alpha は線形のまま
}

TEST(MipChainTest, PreserveAlphaCoverageKeepsThinLinesAcrossMips)
{
	constexpr uint32_t kSize{ 64 };
	const std::vector<uint8_t> rgba{ MakeThinLines(kSize, kSize) };
	const Span<const uint8_t> view{ rgba.data(), rgba.size() };
	const float coverage0{ AlphaCoverageRgba8(view, kSize, kSize, 0.5f) };
	EXPECT_NEAR(coverage0, 1.0f / 8.0f, 1e-4f);

	const std::vector<MipLevelRgba8> naive{ BuildMipChainRgba8(view, kSize, kSize, MipChainOptions{ .mode = MipGenMode::Average }) };
	const std::vector<MipLevelRgba8> preserved{ BuildMipChainRgba8(view, kSize, kSize,
		MipChainOptions{ .mode = MipGenMode::PreserveAlphaCoverage, .coverageThreshold = 0.5f }) };
	ASSERT_EQ(naive.size(), 7u);
	ASSERT_EQ(preserved.size(), 7u);

	// mip2(16x16)以降、素の平均は線が全滅する。カバレッジ保存は「目標以上・過大は 2 倍まで」を保つ
	// (離散データなので等値は取れない。消える方向には倒さない契約)。
	const auto coverageOf{ [](const MipLevelRgba8& level) {
		return AlphaCoverageRgba8(Span<const uint8_t>{ level.pixels.data(), level.pixels.size() },
			level.width, level.height, 0.5f);
	} };
	EXPECT_LT(coverageOf(naive[2]), 0.01f);
	for (size_t mip = 1; mip < 5; ++mip)
	{
		const float scale{ SolveAlphaCoverageScale(
			Span<const uint8_t>{ naive[mip].pixels.data(), naive[mip].pixels.size() }, naive[mip].width, naive[mip].height,
			0.5f, coverage0) };
		std::printf("[mipchain] mip %zu (%ux%u): naive=%.4f preserved=%.4f solvedScale=%.3f alpha0=%u\n",
			mip, naive[mip].width, naive[mip].height, coverageOf(naive[mip]), coverageOf(preserved[mip]), scale,
			static_cast<unsigned>(naive[mip].pixels[3]));
		// 線間隔がテクセル寸法に近づく粗い mip では離散化で過大になる(1/8 → 1/4 → 1/2)。消えないことが契約。
		EXPECT_GE(coverageOf(preserved[mip]), coverage0 - 1e-4f) << "mip " << mip;
	}
}

TEST(MipChainTest, PreserveAlphaCoverageTracksTargetOnSoftDisk)
{
	// 縁がぼけた円盤(実際の葉カード相当)。平均後の alpha が連続値を持つので、カバレッジは目標へ収束する。
	constexpr uint32_t kSize{ 128 };
	std::vector<uint8_t> rgba(static_cast<size_t>(kSize) * kSize * 4u, 255u);
	for (uint32_t y = 0; y < kSize; ++y)
	{
		for (uint32_t x = 0; x < kSize; ++x)
		{
			const float dx{ static_cast<float>(x) + 0.5f - 64.0f };
			const float dy{ static_cast<float>(y) + 0.5f - 64.0f };
			const float r{ std::sqrt(dx * dx + dy * dy) };
			const float alpha{ std::clamp((44.0f - r) / 6.0f, 0.0f, 1.0f) }; // 半径 ~41 で 0.5 を跨ぐ
			rgba[(static_cast<size_t>(y) * kSize + x) * 4u + 3u] = static_cast<uint8_t>(alpha * 255.0f + 0.5f);
		}
	}
	const Span<const uint8_t> view{ rgba.data(), rgba.size() };
	const float coverage0{ AlphaCoverageRgba8(view, kSize, kSize, 0.5f) };
	const std::vector<MipLevelRgba8> preserved{ BuildMipChainRgba8(view, kSize, kSize,
		MipChainOptions{ .mode = MipGenMode::PreserveAlphaCoverage, .coverageThreshold = 0.5f }) };
	ASSERT_EQ(preserved.size(), 8u);
	for (size_t mip = 1; mip < 5; ++mip)
	{
		const float c{ AlphaCoverageRgba8(Span<const uint8_t>{ preserved[mip].pixels.data(), preserved[mip].pixels.size() },
			preserved[mip].width, preserved[mip].height, 0.5f) };
		EXPECT_NEAR(c, coverage0, 0.08f) << "mip " << mip; // mip4 = 8x8 は 1 テクセル = 1.6% の離散化
	}
}
