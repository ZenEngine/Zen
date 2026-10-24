#include "GoldenTestCommon.h"
#include <ZnRhi/Rhi.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// @thirdparty Begin - agfx
// コピー(バッファ⇄バッファ / バッファ⇄テクスチャ / テクスチャ⇄テクスチャ、mip・配列スライス指定)のテストは agfx の
// src/agfx/agfx_tests/tests/test_copy_buffer_to_buffer.cpp / test_copy_buffer_to_texture{,_mip,_slice}.cpp /
// test_copy_texture_to_buffer{,_mip,_slice}.cpp / test_copy_texture_to_texture{,_mip,_slice}.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		/** 詰めた RGBA8 画素列(行パディングなし)。 */
		using Pixels = std::vector<uint8_t>;

		/** fn(x, y, rgba) で各画素の 4 成分(uint32_t)を決め、下位 8 bit に切り詰めた画素列を作る。 */
		template<typename Fn>
		[[nodiscard]] Pixels MakePixels(uint32_t width, uint32_t height, Fn&& fn)
		{
			Pixels pixels(static_cast<size_t>(width) * height * 4);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					uint32_t rgba[4]{};
					fn(x, y, rgba);
					uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * width + x) * 4 };
					for (uint32_t c{ 0 }; c < 4; ++c)
					{
						p[c] = static_cast<uint8_t>(rgba[c] & 0xFFu);
					}
				}
			}
			return pixels;
		}

		/** pixels の矩形 [x0, x0+w) × [y0, y0+h) を source の同じ位置の画素で置き換える(同じ幅の画像同士)。 */
		void CopyWindow(Pixels& pixels, const Pixels& source, uint32_t width, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h)
		{
			for (uint32_t y{ y0 }; y < y0 + h; ++y)
			{
				const size_t offset{ (static_cast<size_t>(y) * width + x0) * 4 };
				std::memcpy(pixels.data() + offset, source.data() + offset, static_cast<size_t>(w) * 4);
			}
		}

		/** バイト列の完全一致(最初に食い違った位置を報告する)。 */
		[[nodiscard]] ::testing::AssertionResult SameBytes(const uint8_t* actual, size_t actualSize, const Pixels& expected)
		{
			if (actualSize != expected.size())
			{
				return ::testing::AssertionFailure() << "サイズ " << actualSize << " 期待 " << expected.size();
			}
			for (size_t i{ 0 }; i < actualSize; ++i)
			{
				if (actual[i] != expected[i])
				{
					return ::testing::AssertionFailure() << "バイト " << i << "(画素 " << i / 4 << " 成分 " << i % 4 << ")= "
						<< static_cast<uint32_t>(actual[i]) << " 期待 " << static_cast<uint32_t>(expected[i]);
				}
			}
			return ::testing::AssertionSuccess();
		}

		[[nodiscard]] ::testing::AssertionResult SameBytes(const std::vector<uint8_t>& actual, const Pixels& expected)
		{
			return SameBytes(actual.data(), actual.size(), expected);
		}

		[[nodiscard]] TestImage ToImage(uint32_t width, uint32_t height, const std::vector<uint8_t>& bytes)
		{
			return TestImage{ .width = width, .height = height, .rgba = bytes };
		}

		/** 詰めた画素列をアップロードバッファへ layout の行ピッチで書く。 */
		void WriteRows(void* mapped, const rhi::TextureUploadLayout& layout, const Pixels& pixels)
		{
			const size_t rowSize{ static_cast<size_t>(layout.rowSizeInBytes) };
			for (uint32_t row{ 0 }; row < layout.numRows; ++row)
			{
				std::memcpy(static_cast<uint8_t*>(mapped) + static_cast<size_t>(row) * layout.rowPitchInBytes,
					pixels.data() + row * rowSize, rowSize);
			}
		}

		// ---- 各テストの模様(agfx のテストの式をそのまま。uint8_t への切り詰めは MakePixels が行う) ----

		/** copy_buffer_to_texture の全面: R/G = 座標ランプ、B = 16 px の市松。 */
		[[nodiscard]] Pixels BufferToTextureBase()
		{
			return MakePixels(128, 128, [](uint32_t x, uint32_t y, uint32_t* c)
				{ c[0] = x * 255 / 127; c[1] = y * 255 / 127; c[2] = ((x / 16 + y / 16) % 2) ? 255u : 0u; c[3] = 255; });
		}

		/** copy_buffer_to_texture のパッチ(32x32): 対角の上は赤、下は青紫。 */
		[[nodiscard]] Pixels BufferToTexturePatch()
		{
			return MakePixels(32, 32, [](uint32_t x, uint32_t y, uint32_t* c)
				{
					const bool upper{ x >= y };
					c[0] = upper ? 255u : 32u; c[1] = 0; c[2] = upper ? 0u : 255u; c[3] = 255;
				});
		}

		/** バッファ → テクスチャ(mip / slice)のコピー元(64x64)。g は mip 版 30、slice 版 25。 */
		[[nodiscard]] Pixels XorSource(uint32_t green)
		{
			return MakePixels(64, 64, [green](uint32_t x, uint32_t y, uint32_t* c)
				{ c[0] = x * 4; c[1] = green; c[2] = (x ^ y) * 4; c[3] = 255; });
		}

		/** テクスチャ → バッファの mip 版: mip m の画素。 */
		[[nodiscard]] Pixels TextureToBufferMip(uint32_t size, uint32_t m)
		{
			return MakePixels(size, size, [m](uint32_t x, uint32_t y, uint32_t* c)
				{ c[0] = x * 3 + m * 97; c[1] = y * 3 + m * 53; c[2] = (x ^ y) + m * 131; c[3] = 255; });
		}

		/** テクスチャ → バッファの slice 版: 層 l の画素。 */
		[[nodiscard]] Pixels TextureToBufferLayer(uint32_t l)
		{
			return MakePixels(64, 64, [l](uint32_t x, uint32_t y, uint32_t* c)
				{ c[0] = x * 4 + l * 61; c[1] = y * 4 + l * 29; c[2] = (x ^ y) * 4 + l * 113; c[3] = 255; });
		}

		/** テクスチャ → テクスチャのコピー先の市松(8 px の斜め縞)。dark は暗い側の青。 */
		[[nodiscard]] Pixels StripeDest(uint32_t size, uint32_t green, uint32_t dark)
		{
			return MakePixels(size, size, [green, dark](uint32_t x, uint32_t y, uint32_t* c)
				{ c[0] = 0; c[1] = green; c[2] = (((x + y) / 8) % 2) ? 255u : dark; c[3] = 255; });
		}
	}

	class GoldenCopyTest : public GoldenRhiTest
	{
	public:
		/** コピー専用の RGBA8 テクスチャ(CopyDst / CopySrc)。layers > 1 で 2D 配列。 */
		[[nodiscard]] rhi::TextureHandle CreateCopyTexture(uint32_t size, uint16_t layers, uint8_t mips, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.depthOrArraySize = layers;
			desc.numMipLevels = mips;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
			desc.debugName = name;
			return Device().CreateTexture(desc);
		}

		/** 1 サブリソースへ初期値を書く(初回使用: Undefined → CopyDst のまま残す)。 */
		void Seed(rhi::TextureHandle texture, const Pixels& pixels, uint32_t slice, uint32_t mip)
		{
			UploadTexture(texture, pixels.data(), slice, mip, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::CopyDst);
		}

		/** CPU から書いたバッファ(Upload、CopySrc)。 */
		[[nodiscard]] rhi::BufferHandle CreateStaging(uint64_t sizeInBytes, const char8_t* name)
		{
			return CreateUploadBuffer(nullptr, sizeInBytes, rhi::BufferUsage::CopySrc, name);
		}

		/** テクスチャのサブリソースを layout どおりに置いたアップロードバッファ。 */
		[[nodiscard]] rhi::BufferHandle CreateStagingFor(const rhi::TextureUploadLayout& layout, const Pixels& pixels, const char8_t* name)
		{
			const rhi::BufferHandle staging{ CreateStaging(layout.totalBytes, name) };
			WriteRows(Device().GetMappedAddress(staging), layout, pixels);
			return staging;
		}
	};

	// 2 回のバッファ間コピー(src 0 → dst 0 の 128 B、src 64 → dst 128 の 128 B)。オフセットの取り違えは golden と食い違う。
	TEST_F(GoldenCopyTest, CopyBufferToBuffer)
	{
		uint32_t words[64]{};
		for (uint32_t i{ 0 }; i < 64; ++i)
		{
			words[i] = 0xC0DE0000u | (i * 7 + 1);
		}
		const rhi::BufferHandle src{ CreateUploadBuffer(words, sizeof(words), rhi::BufferUsage::CopySrc, u8"CopyB2BSource") };
		const rhi::BufferHandle dst{ Device().CreateBuffer({ .sizeInBytes = sizeof(words),
			.usage = rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"CopyB2BDest" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(dst, 0, src, 0, 128);
				ctx.CopyBuffer(dst, 128, src, 64, 128);
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(dst, sizeof(words)) };
		EXPECT_TRUE(MatchesGoldenBytes(bytes, "copy_buffer_to_buffer.bin"));

		Device().DestroyBuffer(dst);
		Device().DestroyBuffer(src);
	}

	// 全面コピーの後に 32x32 のパッチを (16, 64) へ部分コピー(後勝ち)。
	TEST_F(GoldenCopyTest, CopyBufferToTexture)
	{
		const rhi::TextureHandle tex{ CreateCopyTexture(128, 1, 1, u8"CopyB2TTexture") };
		const rhi::TextureCopyRegion patchRegion{ .x = 16, .y = 64, .width = 32, .height = 32 };
		// agfx はパッチを bytesPerRow = 128 で置くが、Zen のバッファ側は行ピッチ 256 整列なので詰め直す(中身は同じ)。
		const rhi::BufferHandle base{ CreateStagingFor(Device().GetTextureUploadLayout(tex, 0), BufferToTextureBase(), u8"CopyB2TBase") };
		const rhi::BufferHandle patch{ CreateStagingFor(Device().GetTextureUploadLayout(tex, patchRegion), BufferToTexturePatch(), u8"CopyB2TPatch") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				ctx.CopyBufferToTexture(tex, 0, 0, base, 0);
				// 同じ画素への 2 回の書き込みを順序付ける。
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
				ctx.CopyBufferToTexture(tex, patchRegion, patch, 0);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		EXPECT_TRUE(MatchesGolden(ReadbackRgba8(tex), "copy_buffer_to_texture.png"));

		Device().DestroyBuffer(patch);
		Device().DestroyBuffer(base);
		Device().DestroyTexture(tex);
	}

	// mip1 だけへコピーし、mip0 の初期値が壊れないこと。
	TEST_F(GoldenCopyTest, CopyBufferToTextureMip)
	{
		const rhi::TextureHandle tex{ CreateCopyTexture(128, 1, 2, u8"CopyB2TMip") };
		const auto seed = [](uint32_t size)
			{
				return MakePixels(size, size, [](uint32_t, uint32_t y, uint32_t* c) { c[0] = 20; c[1] = y * 2; c[2] = 200; c[3] = 255; });
			};
		const Pixels seed0{ seed(128) };
		Seed(tex, seed0, 0, 0);
		Seed(tex, seed(64), 0, 1);

		const Pixels source{ XorSource(30) };
		const rhi::BufferHandle staging{ CreateStagingFor(Device().GetTextureUploadLayout(tex, 1), source, u8"CopyB2TMipSource") };
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBufferToTexture(tex, 1, 0, staging, 0);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		const std::vector<uint8_t> mip1{ ReadbackTextureBytes(tex, 0, 1) };
		const std::vector<uint8_t> mip0{ ReadbackTextureBytes(tex, 0, 0) };
		EXPECT_TRUE(SameBytes(mip1, source)) << "mip1 がコピー元と一致しない";
		EXPECT_TRUE(SameBytes(mip0, seed0)) << "mip0 の初期値が壊れた";
		EXPECT_TRUE(MatchesGolden(ToImage(64, 64, mip1), "copy_buffer_to_texture_mip.png"));

		Device().DestroyBuffer(staging);
		Device().DestroyTexture(tex);
	}

	// 4 層の配列の層 2 だけへコピーし、他の層の初期値が壊れないこと。
	TEST_F(GoldenCopyTest, CopyBufferToTextureSlice)
	{
		constexpr uint32_t kLayers{ 4 };
		const rhi::TextureHandle tex{ CreateCopyTexture(64, kLayers, 1, u8"CopyB2TSlice") };
		std::vector<Pixels> seeds{};
		for (uint32_t l{ 0 }; l < kLayers; ++l)
		{
			seeds.push_back(MakePixels(64, 64, [l](uint32_t, uint32_t y, uint32_t* c) { c[0] = l * 60; c[1] = y * 3; c[2] = 180; c[3] = 255; }));
			Seed(tex, seeds.back(), l, 0);
		}

		const Pixels source{ XorSource(25) };
		const rhi::BufferHandle staging{ CreateStagingFor(Device().GetTextureUploadLayout(tex, 0), source, u8"CopyB2TSliceSource") };
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBufferToTexture(tex, 0, 2, staging, 0);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		for (uint32_t l{ 0 }; l < kLayers; ++l)
		{
			const std::vector<uint8_t> layer{ ReadbackTextureBytes(tex, l, 0) };
			if (l == 2)
			{
				EXPECT_TRUE(SameBytes(layer, source)) << "層 2 がコピー元と一致しない";
				EXPECT_TRUE(MatchesGolden(ToImage(64, 64, layer), "copy_buffer_to_texture_slice.png"));
			}
			else
			{
				EXPECT_TRUE(SameBytes(layer, seeds[l])) << "層 " << l << " の初期値が壊れた";
			}
		}

		Device().DestroyBuffer(staging);
		Device().DestroyTexture(tex);
	}

	// 0xAB で埋めたバッファのオフセット 256 へテクスチャ全面を置く(先頭 256 B は 0xAB のまま)。
	// Zen(D3D12 の配置フットプリント)ではテクスチャ → バッファのバッファ側オフセットは 512 整列が契約
	// (CopyTextureToBuffer の ZEN_EXPECTS)なので、オフセット 256 へは直接置けない。golden のバイト列を再現するため、
	// オフセット 0 の一時バッファへ CopyTextureToBuffer してから CopyBuffer で 256 へ移す(行ピッチ 256 = 行の実サイズ
	// なので一時バッファの中身は詰めた画素列そのもの)。テクスチャ → バッファのオフセット自体は次の 512 版で直接検査する。
	TEST_F(GoldenCopyTest, CopyTextureToBuffer)
	{
		constexpr uint64_t kPrefix{ 256 };
		const rhi::TextureHandle tex{ CreateCopyTexture(64, 1, 1, u8"CopyT2BTexture") };
		const Pixels pixels{ MakePixels(64, 64, [](uint32_t x, uint32_t y, uint32_t* c) { c[0] = x * 4; c[1] = y * 4; c[2] = (x ^ y) * 4; c[3] = 255; }) };
		Seed(tex, pixels, 0, 0);

		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, 0) };
		ASSERT_EQ(layout.rowPitchInBytes, 256u);
		ASSERT_EQ(static_cast<uint64_t>(layout.rowPitchInBytes) * layout.numRows, pixels.size());
		const uint64_t totalBytes{ kPrefix + pixels.size() };

		const rhi::BufferHandle fill{ CreateStaging(totalBytes, u8"CopyT2BFill") };
		std::memset(Device().GetMappedAddress(fill), 0xAB, static_cast<size_t>(totalBytes));
		const rhi::BufferHandle dst{ Device().CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"CopyT2BDest" }) };
		const rhi::BufferHandle temp{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"CopyT2BTemp" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyBuffer(dst, 0, fill, 0, totalBytes);
				ctx.CopyTextureToBuffer(temp, 0, tex, 0, 0);
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopySrc | rhi::PipelineAccess::CopyDst);
				ctx.CopyBuffer(dst, kPrefix, temp, 0, pixels.size());
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(dst, totalBytes) };
		EXPECT_TRUE(MatchesGoldenBytes(bytes, "copy_texture_to_buffer.bin"));

		Device().DestroyBuffer(temp);
		Device().DestroyBuffer(dst);
		Device().DestroyBuffer(fill);
		Device().DestroyTexture(tex);
	}

	// テクスチャ → バッファのオフセット指定そのもの(Zen の整列単位 512 で直接)。先頭 512 B は 0xAB のまま。golden なし。
	TEST_F(GoldenCopyTest, CopyTextureToBufferAtAlignedOffset)
	{
		constexpr uint64_t kPrefix{ rhi::TexturePlacementAlignment };
		const rhi::TextureHandle tex{ CreateCopyTexture(64, 1, 1, u8"CopyT2BAlignedTexture") };
		const Pixels pixels{ MakePixels(64, 64, [](uint32_t x, uint32_t y, uint32_t* c) { c[0] = x * 4; c[1] = y * 4; c[2] = (x ^ y) * 4; c[3] = 255; }) };
		Seed(tex, pixels, 0, 0);

		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, 0) };
		ASSERT_EQ(layout.rowPitchInBytes, 256u);
		const uint64_t totalBytes{ kPrefix + layout.totalBytes };
		const rhi::BufferHandle fill{ CreateStaging(totalBytes, u8"CopyT2BAlignedFill") };
		std::memset(Device().GetMappedAddress(fill), 0xAB, static_cast<size_t>(totalBytes));
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"CopyT2BAlignedReadback" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyBuffer(readback, 0, fill, 0, totalBytes);
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
				ctx.CopyTextureToBuffer(readback, kPrefix, tex, 0, 0);
			});

		const uint8_t* mapped{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		const Pixels prefix(static_cast<size_t>(kPrefix), static_cast<uint8_t>(0xAB));
		EXPECT_TRUE(SameBytes(mapped, static_cast<size_t>(kPrefix), prefix)) << "オフセットより前が書き換えられた";
		EXPECT_TRUE(SameBytes(mapped + kPrefix, pixels.size(), pixels)) << "オフセット以降がテクスチャと一致しない";

		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(fill);
		Device().DestroyTexture(tex);
	}

	// mip1 をバッファ(オフセット 0)へ。
	TEST_F(GoldenCopyTest, CopyTextureToBufferMip)
	{
		const rhi::TextureHandle tex{ CreateCopyTexture(128, 1, 2, u8"CopyT2BMip") };
		Seed(tex, TextureToBufferMip(128, 0), 0, 0);
		const Pixels mip1{ TextureToBufferMip(64, 1) };
		Seed(tex, mip1, 0, 1);

		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, 1) };
		ASSERT_EQ(layout.rowPitchInBytes, 256u); // 64 px × 4 B = 行の実サイズ = 詰めた画素列と同じ並び
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"CopyT2BMipReadback" }) };
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureToBuffer(readback, 0, tex, 1, 0);
			});

		const uint8_t* mapped{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_TRUE(SameBytes(mapped, mip1.size(), mip1)) << "mip1 の画素と一致しない";
		const std::vector<std::byte> bytes(reinterpret_cast<const std::byte*>(mapped), reinterpret_cast<const std::byte*>(mapped) + mip1.size());
		EXPECT_TRUE(MatchesGoldenBytes(bytes, "copy_texture_to_buffer_mip.bin"));

		Device().DestroyBuffer(readback);
		Device().DestroyTexture(tex);
	}

	// 4 層の配列の層 2 をバッファ(オフセット 0)へ。
	TEST_F(GoldenCopyTest, CopyTextureToBufferSlice)
	{
		constexpr uint32_t kLayers{ 4 };
		const rhi::TextureHandle tex{ CreateCopyTexture(64, kLayers, 1, u8"CopyT2BSlice") };
		for (uint32_t l{ 0 }; l < kLayers; ++l)
		{
			Seed(tex, TextureToBufferLayer(l), l, 0);
		}
		const Pixels layer2{ TextureToBufferLayer(2) };

		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, 0) };
		ASSERT_EQ(layout.rowPitchInBytes, 256u);
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"CopyT2BSliceReadback" }) };
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureToBuffer(readback, 0, tex, 0, 2);
			});

		const uint8_t* mapped{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_TRUE(SameBytes(mapped, layer2.size(), layer2)) << "層 2 の画素と一致しない";
		const std::vector<std::byte> bytes(reinterpret_cast<const std::byte*>(mapped), reinterpret_cast<const std::byte*>(mapped) + layer2.size());
		EXPECT_TRUE(MatchesGoldenBytes(bytes, "copy_texture_to_buffer_slice.bin"));

		Device().DestroyBuffer(readback);
		Device().DestroyTexture(tex);
	}

	// 領域 (32, 8) 64x32 を同じ座標へテクスチャ間コピー。
	TEST_F(GoldenCopyTest, CopyTextureToTexture)
	{
		const rhi::TextureHandle src{ CreateCopyTexture(128, 1, 1, u8"CopyT2TSource") };
		const rhi::TextureHandle dst{ CreateCopyTexture(128, 1, 1, u8"CopyT2TDest") };
		Seed(src, MakePixels(128, 128, [](uint32_t x, uint32_t y, uint32_t* c)
			{ c[0] = x * 255 / 127; c[1] = (y % 8) < 4 ? 200u : 60u; c[2] = 0; c[3] = 255; }), 0, 0);
		Seed(dst, StripeDest(128, 0, 80), 0, 0);

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = src, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureRegion(dst, rhi::TextureCopyRegion{ .x = 32, .y = 8 },
					src, rhi::TextureCopyRegion{ .x = 32, .y = 8, .width = 64, .height = 32 });
				ctx.TextureLayoutBarrier({ .texture = dst, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		EXPECT_TRUE(MatchesGolden(ReadbackRgba8(dst), "copy_texture_to_texture.png"));

		Device().DestroyTexture(dst);
		Device().DestroyTexture(src);
	}

	// mip1 の領域 (16, 4) 32x16 を同じ座標へ。dst の mip0 は壊れない。
	TEST_F(GoldenCopyTest, CopyTextureToTextureMip)
	{
		const rhi::TextureHandle src{ CreateCopyTexture(128, 1, 2, u8"CopyT2TMipSource") };
		const rhi::TextureHandle dst{ CreateCopyTexture(128, 1, 2, u8"CopyT2TMipDest") };
		const auto srcPixels = [](uint32_t size, uint32_t m)
			{
				return MakePixels(size, size, [m](uint32_t x, uint32_t y, uint32_t* c) { c[0] = x * 4 + m * 89; c[1] = y * 4 + m * 41; c[2] = 0; c[3] = 255; });
			};
		// agfx の式は C++ の優先順位で cond ? 255 : (80 - mip*40)。
		const Pixels dst0{ StripeDest(128, 0, 80) };
		const Pixels dst1{ StripeDest(64, 0, 40) };
		const Pixels src1{ srcPixels(64, 1) };
		Seed(src, srcPixels(128, 0), 0, 0);
		Seed(src, src1, 0, 1);
		Seed(dst, dst0, 0, 0);
		Seed(dst, dst1, 0, 1);

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = src, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureRegion(dst, rhi::TextureCopyRegion{ .mipLevel = 1, .x = 16, .y = 4 },
					src, rhi::TextureCopyRegion{ .mipLevel = 1, .x = 16, .y = 4, .width = 32, .height = 16 });
				ctx.TextureLayoutBarrier({ .texture = dst, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		Pixels expected1{ dst1 };
		CopyWindow(expected1, src1, 64, 16, 4, 32, 16);
		const std::vector<uint8_t> mip1{ ReadbackTextureBytes(dst, 0, 1) };
		const std::vector<uint8_t> mip0{ ReadbackTextureBytes(dst, 0, 0) };
		EXPECT_TRUE(SameBytes(mip1, expected1)) << "dst の mip1 が期待と一致しない";
		EXPECT_TRUE(SameBytes(mip0, dst0)) << "dst の mip0 が壊れた";
		EXPECT_TRUE(MatchesGolden(ToImage(64, 64, mip1), "copy_texture_to_texture_mip.png"));

		Device().DestroyTexture(dst);
		Device().DestroyTexture(src);
	}

	// 層 2 の領域 (16, 4) 32x16 を同じ座標へ。dst の他の層は壊れない。
	TEST_F(GoldenCopyTest, CopyTextureToTextureSlice)
	{
		constexpr uint32_t kLayers{ 4 };
		const rhi::TextureHandle src{ CreateCopyTexture(64, kLayers, 1, u8"CopyT2TSliceSource") };
		const rhi::TextureHandle dst{ CreateCopyTexture(64, kLayers, 1, u8"CopyT2TSliceDest") };
		std::vector<Pixels> srcLayers{};
		std::vector<Pixels> dstLayers{};
		for (uint32_t l{ 0 }; l < kLayers; ++l)
		{
			srcLayers.push_back(MakePixels(64, 64, [l](uint32_t x, uint32_t y, uint32_t* c) { c[0] = x * 4 + l * 47; c[1] = y * 4 + l * 83; c[2] = 0; c[3] = 255; }));
			dstLayers.push_back(StripeDest(64, l * 55, 80));
			Seed(src, srcLayers.back(), l, 0);
			Seed(dst, dstLayers.back(), l, 0);
		}

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = src, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureRegion(dst, rhi::TextureCopyRegion{ .firstSlice = 2, .sliceCount = 1, .x = 16, .y = 4 },
					src, rhi::TextureCopyRegion{ .firstSlice = 2, .sliceCount = 1, .x = 16, .y = 4, .width = 32, .height = 16 });
				ctx.TextureLayoutBarrier({ .texture = dst, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		Pixels expected2{ dstLayers[2] };
		CopyWindow(expected2, srcLayers[2], 64, 16, 4, 32, 16);
		for (uint32_t l{ 0 }; l < kLayers; ++l)
		{
			const std::vector<uint8_t> layer{ ReadbackTextureBytes(dst, l, 0) };
			if (l == 2)
			{
				EXPECT_TRUE(SameBytes(layer, expected2)) << "dst の層 2 が期待と一致しない";
				EXPECT_TRUE(MatchesGolden(ToImage(64, 64, layer), "copy_texture_to_texture_slice.png"));
			}
			else
			{
				EXPECT_TRUE(SameBytes(layer, dstLayers[l])) << "dst の層 " << l << " が壊れた";
			}
		}

		Device().DestroyTexture(dst);
		Device().DestroyTexture(src);
	}
}
// @thirdparty End - agfx
