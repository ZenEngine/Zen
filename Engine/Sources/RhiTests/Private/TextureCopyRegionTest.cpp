#include "RhiTestFixture.h"
#include <cstdint>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include "TestImage.h"
#include <cstring>
#include <vector>

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 8 };

		/** 単色で塗った RGBA8 テクスチャ(CopyDst/CopySrc)。 */
		[[nodiscard]] rhi::TextureHandle CreateSolid(RhiTest& test, rhi::Device& device, const uint8_t rgba[4], const char* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kSize;
			desc.height = kSize;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
			desc.debugName = reinterpret_cast<const char8_t*>(name);
			const rhi::TextureHandle tex{ device.CreateTexture(desc) };

			const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(tex, 0) };
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SolidStaging" }) };
			uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes + x * 4, rgba, 4);
				}
			}
			test.SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
					ctx.CopyBufferToTexture(tex, 0, 0, staging, 0);
				});
			device.DestroyBuffer(staging);
			return tex;
		}

		void ExpectPixel(const TestImage& image, uint32_t x, uint32_t y, const uint8_t rgba[4])
		{
			const uint8_t* p{ image.PixelAt(x, y) };
			EXPECT_EQ(p[0], rgba[0]) << "(" << x << "," << y << ")";
			EXPECT_EQ(p[1], rgba[1]) << "(" << x << "," << y << ")";
			EXPECT_EQ(p[2], rgba[2]) << "(" << x << "," << y << ")";
		}
	}

	// バッファ → テクスチャの部分領域アップロード。4x4 の赤を (2,2) へ置き、他は元の青のまま。
	TEST_F(RhiTest, CopyBufferToTextureRegion)
	{
		const uint8_t blue[4]{ 0, 0, 255, 255 };
		const uint8_t red[4]{ 255, 0, 0, 255 };
		const rhi::TextureHandle tex{ CreateSolid(*this, Device(), blue, "RegionDst") };

		const rhi::TextureCopyRegion region{ .x = 2, .y = 2, .width = 4, .height = 4 };
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, region) };
		EXPECT_EQ(layout.rowSizeInBytes, 16u);
		EXPECT_EQ(layout.numRows, 4u);

		const rhi::BufferHandle staging{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RegionStaging" }) };
		uint8_t* mapped{ static_cast<uint8_t*>(Device().GetMappedAddress(staging)) };
		for (uint32_t y{ 0 }; y < 4; ++y)
		{
			for (uint32_t x{ 0 }; x < 4; ++x)
			{
				std::memcpy(mapped + y * layout.rowPitchInBytes + x * 4, red, 4);
			}
		}

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				// CreateSolid の後なので CopyDst レイアウトのまま。
				ctx.CopyBufferToTexture(tex, region, staging, 0);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(tex) };
		ExpectPixel(image, 0, 0, blue);
		ExpectPixel(image, 1, 1, blue);
		ExpectPixel(image, 2, 2, red);
		ExpectPixel(image, 5, 5, red);
		ExpectPixel(image, 6, 6, blue);
		ExpectPixel(image, 7, 7, blue);
		ExpectPixel(image, 2, 6, blue);
		ExpectPixel(image, 6, 2, blue);
		SaveArtifact(image, "copy_region_upload.png");

		Device().DestroyBuffer(staging);
		Device().DestroyTexture(tex);
	}

	// テクスチャ間の部分領域コピー: 赤テクスチャの (4,4)-(8,8) を青テクスチャの (0,0) へ。
	TEST_F(RhiTest, CopyTextureRegionBetweenTextures)
	{
		const uint8_t blue[4]{ 0, 0, 255, 255 };
		const uint8_t red[4]{ 255, 0, 0, 255 };
		const rhi::TextureHandle src{ CreateSolid(*this, Device(), red, "RegionSrc") };
		const rhi::TextureHandle dst{ CreateSolid(*this, Device(), blue, "RegionDst2") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = src, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureRegion(dst, rhi::TextureCopyRegion{ .x = 0, .y = 0 },
					src, rhi::TextureCopyRegion{ .x = 4, .y = 4, .width = 4, .height = 4 });
				ctx.TextureLayoutBarrier({ .texture = dst, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(dst) };
		ExpectPixel(image, 0, 0, red);
		ExpectPixel(image, 3, 3, red);
		ExpectPixel(image, 4, 4, blue);
		ExpectPixel(image, 7, 0, blue);
		ExpectPixel(image, 0, 7, blue);
		SaveArtifact(image, "copy_region_texture.png");

		Device().DestroyTexture(src);
		Device().DestroyTexture(dst);
	}

	// テクスチャの部分領域 → バッファ(部分リードバック)。領域外のピクセルはバッファへ来ない。
	TEST_F(RhiTest, CopyTextureToBufferRegion)
	{
		const uint8_t blue[4]{ 0, 0, 255, 255 };
		const uint8_t green[4]{ 0, 255, 0, 255 };
		const rhi::TextureHandle tex{ CreateSolid(*this, Device(), blue, "RegionReadback") };

		// 左上 2x2 を緑にする(部分アップロード)。
		const rhi::TextureCopyRegion greenRegion{ .x = 0, .y = 0, .width = 2, .height = 2 };
		const rhi::TextureUploadLayout greenLayout{ Device().GetTextureUploadLayout(tex, greenRegion) };
		const rhi::BufferHandle upload{ Device().CreateBuffer({ .sizeInBytes = greenLayout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"GreenUpload" }) };
		uint8_t* mapped{ static_cast<uint8_t*>(Device().GetMappedAddress(upload)) };
		for (uint32_t y{ 0 }; y < 2; ++y)
		{
			for (uint32_t x{ 0 }; x < 2; ++x)
			{
				std::memcpy(mapped + y * greenLayout.rowPitchInBytes + x * 4, green, 4);
			}
		}

		// (1,1)-(4,4) の 3x3 を読み戻す: (1,1) だけ緑、残りは青。
		const rhi::TextureCopyRegion readRegion{ .x = 1, .y = 1, .width = 3, .height = 3 };
		const rhi::TextureUploadLayout readLayout{ Device().GetTextureUploadLayout(tex, readRegion) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = readLayout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RegionReadbackBuffer" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBufferToTexture(tex, greenRegion, upload, 0);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
				ctx.CopyTextureToBuffer(readback, 0, tex, readRegion);
			});

		const uint8_t* result{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		const auto pixel = [&](uint32_t x, uint32_t y) { return result + y * readLayout.rowPitchInBytes + x * 4; };
		EXPECT_EQ(pixel(0, 0)[1], 255u); // 元の (1,1) = 緑
		EXPECT_EQ(pixel(0, 0)[2], 0u);
		EXPECT_EQ(pixel(1, 0)[2], 255u); // 元の (2,1) = 青
		EXPECT_EQ(pixel(0, 1)[2], 255u); // 元の (1,2) = 青
		EXPECT_EQ(pixel(2, 2)[2], 255u); // 元の (3,3) = 青

		Device().DestroyBuffer(upload);
		Device().DestroyBuffer(readback);
		Device().DestroyTexture(tex);
	}

	// トランジェント確保をコピー元にする: ステージングバッファを作らず、AllocateTransient(512 整列)へ書いて
	// その buffer/offset で部分領域を更新する(毎フレームの小さなテクスチャ更新の最短経路)。
	TEST_F(RhiTest, CopyBufferToTextureRegionFromTransient)
	{
		const uint8_t blue[4]{ 0, 0, 255, 255 };
		const uint8_t green[4]{ 0, 255, 0, 255 };
		const rhi::TextureHandle tex{ CreateSolid(*this, Device(), blue, "TransientRegionDst") };

		const rhi::TextureCopyRegion region{ .x = 1, .y = 1, .width = 2, .height = 2 };
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, region) };
		const rhi::TransientAllocation staging{ Device().AllocateTransient(layout.totalBytes, rhi::TexturePlacementAlignment) };
		ASSERT_TRUE(staging.buffer.IsValid());
		EXPECT_EQ(staging.offsetInBytes % rhi::TexturePlacementAlignment, 0u);
		uint8_t* mapped{ static_cast<uint8_t*>(staging.cpuAddress) };
		for (uint32_t y{ 0 }; y < 2; ++y)
		{
			for (uint32_t x{ 0 }; x < 2; ++x)
			{
				std::memcpy(mapped + y * layout.rowPitchInBytes + x * 4, green, 4);
			}
		}

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBufferToTexture(tex, region, staging.buffer, staging.offsetInBytes);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(tex) };
		ExpectPixel(image, 0, 0, blue);
		ExpectPixel(image, 1, 1, green);
		ExpectPixel(image, 2, 2, green);
		ExpectPixel(image, 3, 3, blue);

		Device().DestroyTexture(tex);
	}

	// 配列スライスの一括アップロード: 2 スライスを 1 バッファ(slicePitch 間隔)から。
	TEST_F(RhiTest, CopyBufferToTextureArraySlices)
	{
		rhi::TextureCreateDesc desc{};
		desc.width = 4;
		desc.height = 4;
		desc.depthOrArraySize = 2;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
		desc.debugName = u8"ArrayRegion";
		const rhi::TextureHandle tex{ Device().CreateTexture(desc) };

		const rhi::TextureCopyRegion allSlices{}; // mip0 / 全スライス / 全域
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, allSlices) };
		EXPECT_EQ(layout.numSlices, 2u);
		EXPECT_EQ(layout.slicePitchInBytes % rhi::TexturePlacementAlignment, 0u);

		const uint8_t colors[2][4]{ { 255, 0, 0, 255 }, { 0, 255, 0, 255 } };
		const rhi::BufferHandle upload{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ArrayUpload" }) };
		uint8_t* mapped{ static_cast<uint8_t*>(Device().GetMappedAddress(upload)) };
		for (uint32_t slice{ 0 }; slice < 2; ++slice)
		{
			for (uint32_t y{ 0 }; y < 4; ++y)
			{
				for (uint32_t x{ 0 }; x < 4; ++x)
				{
					std::memcpy(mapped + slice * layout.slicePitchInBytes + y * layout.rowPitchInBytes + x * 4, colors[slice], 4);
				}
			}
		}

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				ctx.CopyBufferToTexture(tex, allSlices, upload, 0);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage slice0{ ReadbackRgba8(tex, 0) };
		const TestImage slice1{ ReadbackRgba8(tex, 1) };
		ExpectPixel(slice0, 2, 2, colors[0]);
		ExpectPixel(slice1, 2, 2, colors[1]);

		Device().DestroyBuffer(upload);
		Device().DestroyTexture(tex);
	}
}
