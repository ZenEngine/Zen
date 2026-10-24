#include <ZnTextureCook/MipChain.h>

#include "SrgbTables.inl"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace zen
{
	namespace
	{
		// sRGB <-> 線形(IEC 61966-2-1)は定数表(SrgbTables.inl)で行い、実行時に pow を使わない。
		// pow(float) は最適化の有無で最後のビットが変わることがあり、mip の値が Debug / Profile で 1 ずれて
		// cook の出力が構成によって変わっていた(cook キャッシュを構成間で共有する前提。EditorPerfMeasurement.md §9)。
		// 線形 → sRGB 8bit は「値以下のしきい値の個数」= 比較だけで決まる(旧実装の round(255 * linearToSrgb(x)) と同じ割り当て)。
		[[nodiscard]] uint8_t LinearToSrgbByte(const float linear) noexcept
		{
			const float* const begin{ SrgbTables::ToSrgbThreshold };
			const float* const end{ begin + std::size(SrgbTables::ToSrgbThreshold) };
			return static_cast<uint8_t>(std::upper_bound(begin, end, linear) - begin);
		}
		[[nodiscard]] uint8_t ToByte(float unit) noexcept
		{
			return static_cast<uint8_t>(std::clamp(unit * 255.0f + 0.5f, 0.0f, 255.0f));
		}

		// 2x2 ボックス(奇数辺は端を複製)。srgb は RGB だけ線形で平均する。
		MipLevelRgba8 Downsample(const MipLevelRgba8& src, const MipChainOptions& options)
		{
			MipLevelRgba8 dst{};
			dst.width = NextMipExtent(src.width);
			dst.height = NextMipExtent(src.height);
			dst.pixels.resize(static_cast<size_t>(dst.width) * dst.height * 4u);
			const auto srcAt{ [&](uint32_t x, uint32_t y, int c) -> uint8_t {
				x = std::min(x, src.width - 1u);
				y = std::min(y, src.height - 1u);
				return src.pixels[(static_cast<size_t>(y) * src.width + x) * 4u + static_cast<size_t>(c)];
			} };
			for (uint32_t y = 0; y < dst.height; ++y)
			{
				for (uint32_t x = 0; x < dst.width; ++x)
				{
					const uint32_t sx{ x * 2u }, sy{ y * 2u };
					float sum[4]{};
					for (int c = 0; c < 4; ++c)
					{
						const uint8_t t00{ srcAt(sx, sy, c) }, t10{ srcAt(sx + 1u, sy, c) };
						const uint8_t t01{ srcAt(sx, sy + 1u, c) }, t11{ srcAt(sx + 1u, sy + 1u, c) };
						if (options.srgb && c < 3)
						{
							const float* const lut{ SrgbTables::ToLinear };
							sum[c] = (lut[t00] + lut[t10] + lut[t01] + lut[t11]) * 0.25f;
						}
						else
						{
							sum[c] = (static_cast<float>(t00) + t10 + t01 + t11) * (0.25f / 255.0f);
						}
					}
					if (options.renormalizeRgbAsNormal)
					{
						float n[3]{ sum[0] * 2.0f - 1.0f, sum[1] * 2.0f - 1.0f, sum[2] * 2.0f - 1.0f };
						const float l{ std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
						if (l > 1e-6f)
						{
							for (float& v : n) { v = v / l * 0.5f + 0.5f; }
							sum[0] = n[0]; sum[1] = n[1]; sum[2] = n[2];
						}
					}
					uint8_t* out{ &dst.pixels[(static_cast<size_t>(y) * dst.width + x) * 4u] };
					for (int c = 0; c < 4; ++c)
					{
						out[c] = (options.srgb && c < 3) ? LinearToSrgbByte(sum[c]) : ToByte(sum[c]);
					}
				}
			}
			return dst;
		}
	}

	uint32_t MipChainLength(uint32_t width, uint32_t height) noexcept
	{
		uint32_t count{ 1 };
		while (width > 1u || height > 1u)
		{
			width = NextMipExtent(width);
			height = NextMipExtent(height);
			++count;
		}
		return count;
	}

	float AlphaCoverageRgba8(
		Span<const uint8_t> rgba, uint32_t width, uint32_t height, float threshold, float scale) noexcept
	{
		const size_t count{ static_cast<size_t>(width) * height };
		if (count == 0 || rgba.size() < count * 4u)
		{
			return 0.0f;
		}
		size_t covered{ 0 };
		for (size_t i = 0; i < count; ++i)
		{
			const float alpha{ static_cast<float>(rgba[i * 4u + 3u]) / 255.0f * scale };
			covered += alpha >= threshold ? 1u : 0u;
		}
		return static_cast<float>(covered) / static_cast<float>(count);
	}

	float SolveAlphaCoverageScale(
		Span<const uint8_t> rgba, uint32_t width, uint32_t height, float threshold, float targetCoverage) noexcept
	{
		// カバレッジは scale に対して単調非減少(階段関数)。目標を跨ぐ境界を二分探索で挟む。
		float lo{ 0.5f };
		float hi{ 16.0f };
		const float coverageLo{ AlphaCoverageRgba8(rgba, width, height, threshold, lo) };
		const float coverageHi{ AlphaCoverageRgba8(rgba, width, height, threshold, hi) };
		if (coverageHi < targetCoverage)
		{
			return hi; // どれだけ上げても届かない(退化)= 上限
		}
		if (coverageLo >= targetCoverage)
		{
			return lo; // 下限でも満たす = 最小値
		}
		for (int iteration = 0; iteration < 24; ++iteration)
		{
			const float mid{ 0.5f * (lo + hi) };
			if (AlphaCoverageRgba8(rgba, width, height, threshold, mid) >= targetCoverage)
			{
				hi = mid;
			}
			else
			{
				lo = mid;
			}
		}
		// 境界の上側(カバレッジ >= 目標を満たす最小スケール)を採る。最近傍規則だと離散データで「0 の方が近い」
		// ケースが起き、葉・草が粗い mip で丸ごと消える(M2 テストで実測)。過大は許容、消失は不許容。
		return hi;
	}

	std::vector<MipLevelRgba8> BuildMipChainRgba8(
		Span<const uint8_t> rgba, uint32_t width, uint32_t height, const MipChainOptions& options)
	{
		std::vector<MipLevelRgba8> chain{};
		const size_t byteCount{ static_cast<size_t>(width) * height * 4u };
		if (width == 0 || height == 0 || rgba.size() < byteCount)
		{
			return chain;
		}
		MipLevelRgba8 level0{};
		level0.width = width;
		level0.height = height;
		level0.pixels.assign(rgba.begin(), rgba.begin() + static_cast<std::ptrdiff_t>(byteCount));
		chain.push_back(std::move(level0));
		if (options.mode == MipGenMode::None)
		{
			return chain;
		}

		const float targetCoverage{ options.mode == MipGenMode::PreserveAlphaCoverage
			? AlphaCoverageRgba8(rgba, width, height, options.coverageThreshold) : 0.0f };
		const uint32_t length{ MipChainLength(width, height) };
		chain.reserve(length);
		// 次段は**未スケール**の前段から作る(スケール済みから作るとスケールが段ごとに累積して発散する)。
		MipLevelRgba8 unscaled{ chain.front() };
		for (uint32_t mip = 1; mip < length; ++mip)
		{
			unscaled = Downsample(unscaled, options);
			MipLevelRgba8 next{ unscaled };
			if (options.mode == MipGenMode::PreserveAlphaCoverage && targetCoverage > 0.0f)
			{
				const float scale{ SolveAlphaCoverageScale(
					Span<const uint8_t>{ next.pixels.data(), next.pixels.size() }, next.width, next.height,
					options.coverageThreshold, targetCoverage) };
				for (size_t i = 3; i < next.pixels.size(); i += 4)
				{
					next.pixels[i] = ToByte(static_cast<float>(next.pixels[i]) / 255.0f * scale);
				}
			}
			chain.push_back(std::move(next));
		}
		return chain;
	}

	std::vector<MipLevelRgba32F> BuildMipChainRgba32f(
		Span<const float> rgba, uint32_t width, uint32_t height, MipGenMode mode)
	{
		std::vector<MipLevelRgba32F> chain{};
		const size_t elementCount{ static_cast<size_t>(width) * height * 4u };
		if (width == 0 || height == 0 || rgba.size() < elementCount)
		{
			return chain;
		}
		MipLevelRgba32F level0{};
		level0.width = width;
		level0.height = height;
		level0.pixels.assign(rgba.begin(), rgba.begin() + static_cast<std::ptrdiff_t>(elementCount));
		chain.push_back(std::move(level0));
		if (mode == MipGenMode::None)
		{
			return chain;
		}

		const uint32_t length{ MipChainLength(width, height) };
		chain.reserve(length);
		for (uint32_t mip = 1; mip < length; ++mip)
		{
			const MipLevelRgba32F& src{ chain.back() };
			MipLevelRgba32F dst{};
			dst.width = NextMipExtent(src.width);
			dst.height = NextMipExtent(src.height);
			dst.pixels.resize(static_cast<size_t>(dst.width) * dst.height * 4u);
			const auto srcAt{ [&](uint32_t x, uint32_t y, int c) -> float {
				x = std::min(x, src.width - 1u);
				y = std::min(y, src.height - 1u);
				return src.pixels[(static_cast<size_t>(y) * src.width + x) * 4u + static_cast<size_t>(c)];
			} };
			for (uint32_t y = 0; y < dst.height; ++y)
			{
				for (uint32_t x = 0; x < dst.width; ++x)
				{
					const uint32_t sx{ x * 2u }, sy{ y * 2u };
					float* out{ &dst.pixels[(static_cast<size_t>(y) * dst.width + x) * 4u] };
					for (int c = 0; c < 4; ++c)
					{
						out[c] = (srcAt(sx, sy, c) + srcAt(sx + 1u, sy, c)
							+ srcAt(sx, sy + 1u, c) + srcAt(sx + 1u, sy + 1u, c)) * 0.25f;
					}
				}
			}
			chain.push_back(std::move(dst));
		}
		return chain;
	}
}
