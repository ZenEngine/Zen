#pragma once
#include <cstdint>
#include <vector>

namespace zen::test
{
	/** RGBA8の単純な画像。リードバック結果の検証とPNG保存に使う。 */
	struct TestImage final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<uint8_t> rgba{}; // width*height*4、行パディングなし

		[[nodiscard]] const uint8_t* PixelAt(uint32_t x, uint32_t y) const
		{
			return rgba.data() + (static_cast<size_t>(y) * width + x) * 4;
		}
		[[nodiscard]] uint8_t* PixelAt(uint32_t x, uint32_t y)
		{
			return rgba.data() + (static_cast<size_t>(y) * width + x) * 4;
		}
	};

	/** RGBA32F の画像。HDR(浮動小数)ターゲットのリードバック結果と .hdr golden の比較に使う。 */
	struct TestImageF final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<float> rgba{}; // width*height*4、行パディングなし

		[[nodiscard]] const float* PixelAt(uint32_t x, uint32_t y) const
		{
			return rgba.data() + (static_cast<size_t>(y) * width + x) * 4;
		}
		[[nodiscard]] float* PixelAt(uint32_t x, uint32_t y)
		{
			return rgba.data() + (static_cast<size_t>(y) * width + x) * 4;
		}
	};

	/** PNGとして保存する(Saved/RhiTests/配下を想定)。失敗時false。 */
	[[nodiscard]] bool SavePng(const TestImage& image, const char* path);

	/** Radiance HDR(RGBE)として保存する。失敗時false。 */
	[[nodiscard]] bool SaveHdr(const TestImageF& image, const char* path);

	/** PNG(メモリ上)を RGBA8 へ展開する。失敗時false。 */
	[[nodiscard]] bool DecodePng(const uint8_t* data, size_t size, TestImage& outImage);

	/** Radiance HDR(メモリ上)を RGBA32F へ展開する(アルファは 1)。失敗時false。 */
	[[nodiscard]] bool DecodeHdr(const uint8_t* data, size_t size, TestImageF& outImage);
}
