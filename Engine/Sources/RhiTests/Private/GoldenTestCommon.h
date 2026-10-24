#pragma once
#include "Golden.h"
#include "RhiTestFixture.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <string>

// @thirdparty Begin - agfx
// golden 照合テストの共通部は agfx の src/agfx/agfx_tests/tests と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
/**
* golden 画像と照合する RHI テスト(GoldenRhiTest.*)の共通部。
*
*/
namespace zen::test
{
	class GoldenRhiTest : public RhiTest
	{
	public:
		/** 任意寸法・形式のカラーターゲット(最適化クリア値 = clearColor。パスのクリア値と一致させないとデバッグ層が警告する)。 */
		[[nodiscard]] rhi::TextureHandle CreateTarget(uint32_t width, uint32_t height, rhi::TextureFormat format, const LinearColor& clearColor,
			rhi::TextureUsage extraUsage, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySource | extraUsage;
			desc.clearColor[0] = clearColor.GetR();
			desc.clearColor[1] = clearColor.GetG();
			desc.clearColor[2] = clearColor.GetB();
			desc.clearColor[3] = clearColor.GetA();
			desc.debugName = name;
			return Device().CreateTexture(desc);
		}

		/** 深度ターゲット(最適化クリア値 = clearDepth)。 */
		[[nodiscard]] rhi::TextureHandle CreateDepthTarget(uint32_t width, uint32_t height, rhi::TextureFormat format, float clearDepth,
			rhi::TextureUsage extraUsage, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::DepthStencil | extraUsage;
			desc.clearDepth = clearDepth;
			desc.debugName = name;
			return Device().CreateTexture(desc);
		}

		/** UNORM8 の 1 色(期待値表の記述用)。 */
		struct Rgba8 final
		{
			uint8_t r{ 0 };
			uint8_t g{ 0 };
			uint8_t b{ 0 };
			uint8_t a{ 0 };
		};

		/** 矩形 [x0, x1) × [y0, y1) の全画素が expected と許容差以内か。 */
		[[nodiscard]] static ::testing::AssertionResult RegionIs(const TestImage& image, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
			const Rgba8& expected, uint8_t tolerance = 1)
		{
			const uint8_t e[4]{ expected.r, expected.g, expected.b, expected.a };
			for (uint32_t y{ y0 }; y < y1; ++y)
			{
				for (uint32_t x{ x0 }; x < x1; ++x)
				{
					const uint8_t* p{ image.PixelAt(x, y) };
					for (uint32_t c{ 0 }; c < 4; ++c)
					{
						const int32_t d{ static_cast<int32_t>(p[c]) - static_cast<int32_t>(e[c]) };
						if (d > tolerance || -d > tolerance)
						{
							return ::testing::AssertionFailure() << "(" << x << "," << y << ") = (" << static_cast<uint32_t>(p[0]) << ","
								<< static_cast<uint32_t>(p[1]) << "," << static_cast<uint32_t>(p[2]) << "," << static_cast<uint32_t>(p[3])
								<< ") 期待 (" << static_cast<uint32_t>(e[0]) << "," << static_cast<uint32_t>(e[1]) << ","
								<< static_cast<uint32_t>(e[2]) << "," << static_cast<uint32_t>(e[3]) << ")";
						}
					}
				}
			}
			return ::testing::AssertionSuccess();
		}
	};

	/** golden のファイル名からパラメータ化テストのケース名を作る(拡張子を落とし、英数字以外を _ にする)。 */
	[[nodiscard]] inline std::string GoldenCaseName(const char* golden)
	{
		std::string name{ golden };
		const size_t dot{ name.find_last_of('.') };
		if (dot != std::string::npos)
		{
			name.resize(dot);
		}
		for (char& c : name)
		{
			const bool alnum{ (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') };
			c = alnum ? c : '_';
		}
		return name;
	}

	/**
	* depth / blend / indirect 系の場面が共有する「3 本の柱」の画素範囲(128x128 ターゲット)。
	* 柱 i = x [10 + 38i, 42 + 38i) × y [32, 96)。Shaders/SceneCommon.slang の ColumnCorner と一致させる。
	*/
	inline constexpr uint32_t kColumnX0[3]{ 10, 48, 86 };
	inline constexpr uint32_t kColumnWidth{ 32 };
	inline constexpr uint32_t kColumnY0{ 32 };
	inline constexpr uint32_t kColumnY1{ 96 };
}
// @thirdparty End - agfx
