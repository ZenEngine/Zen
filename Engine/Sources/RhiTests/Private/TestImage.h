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
	};

	/** PNGとして保存する(Saved/RhiTests/配下を想定)。失敗時false。 */
	[[nodiscard]] bool SavePng(const TestImage& image, const char* path);
}
