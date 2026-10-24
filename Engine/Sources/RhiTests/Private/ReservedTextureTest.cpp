#include "RhiTestFixture.h"
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>
#include <cstring>

namespace zen::test
{
	namespace
	{
		/** 1024² RGBA8・11 mip の予約テクスチャ(RGBA8 のタイルは 128x128 texel)。 */
		[[nodiscard]] rhi::TextureHandle CreateReservedRgba(rhi::Device& device)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = 1024;
			desc.height = 1024;
			desc.numMipLevels = 11;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
			desc.debugName = u8"ReservedTest";
			return device.CreateReservedTexture(desc);
		}
	}

	// タイル構成: mip 0..3 は mip 単位でマップでき(1024→128 texel でタイル 8x8 → 1x1)、それ以下は mip tail。
	TEST_F(RhiTest, ReservedTextureTilingPerMip)
	{
		const rhi::TextureHandle texture{ CreateReservedRgba(Device()) };
		ASSERT_TRUE(texture.IsValid());
		const rhi::ReservedTextureTiling& tiling{ Device().GetReservedTextureTiling(texture) };
		EXPECT_EQ(tiling.tileWidthTexels, 128u);
		EXPECT_EQ(tiling.tileHeightTexels, 128u);
		EXPECT_EQ(tiling.numStandardMips, 4u);
		EXPECT_EQ(tiling.MipTileCount(0), 64u);
		EXPECT_EQ(tiling.MipTileCount(1), 16u);
		EXPECT_EQ(tiling.MipTileCount(3), 1u);
		EXPECT_EQ(tiling.numStandardMips + tiling.numPackedMips, 11u);
		EXPECT_GE(tiling.packedTileCount, 1u);
		// SRV は作った時点で確定している(mip の出し入れで変わらない)。
		EXPECT_NE(Device().GetSrvIndex(texture), rhi::InvalidBindlessIndex);
		Device().DestroyTexture(texture);
	}

	// mip 1 と mip tail だけをマップし、mip 1 に書いた内容を読み戻せる。アンマップで割当量(マップ中のタイル)が減る。
	TEST_F(RhiTest, ReservedTextureMapUploadReadbackAndUnmap)
	{
		const rhi::VideoMemoryBreakdown before{ Device().CollectVideoMemoryBreakdown() };
		const rhi::TextureHandle texture{ CreateReservedRgba(Device()) };
		ASSERT_TRUE(texture.IsValid());
		const rhi::ReservedTextureTiling& tiling{ Device().GetReservedTextureTiling(texture) };
		const uint32_t mip1Tiles{ tiling.MipTileCount(1) };

		const rhi::HeapHandle heap{ Device().CreateTileHeap(64 * rhi::ReservedTileSizeInBytes, u8"ReservedTestTiles") };
		ASSERT_TRUE(heap.IsValid());

		// 作っただけ(未マップ)では割当量 0。
		const rhi::VideoMemoryBreakdown created{ Device().CollectVideoMemoryBreakdown() };
		EXPECT_EQ(created.Category(rhi::VideoMemoryCategory::ReadOnlyTexture).allocatedBytes,
			before.Category(rhi::VideoMemoryCategory::ReadOnlyTexture).allocatedBytes);
		// mip 1 は 2 つの範囲に分けて置く(前半 = ヒープ先頭、後半 = 離れた位置)= 断片を埋める使い方。
		const uint32_t half{ mip1Tiles / 2 };
		const rhi::ReservedTileMapping mappings[]
		{
			{ .mip = 1, .heap = heap, .heapTileOffset = 0, .firstTile = 0, .tileCount = half },
			{ .mip = 1, .heap = heap, .heapTileOffset = 40, .firstTile = half, .tileCount = mip1Tiles - half },
			{ .packedMipTail = true, .heap = heap, .heapTileOffset = 20 },
		};
		Device().UpdateReservedTextureMappings(rhi::CommandQueueType::Graphics, texture, mappings);

		const rhi::VideoMemoryBreakdown mapped{ Device().CollectVideoMemoryBreakdown() };
		EXPECT_EQ(mapped.Category(rhi::VideoMemoryCategory::ReadOnlyTexture).allocatedBytes,
			before.Category(rhi::VideoMemoryCategory::ReadOnlyTexture).allocatedBytes
				+ static_cast<uint64_t>(mip1Tiles + tiling.packedTileCount) * rhi::ReservedTileSizeInBytes);
		EXPECT_EQ(mapped.heaps.tileHeapBytes, before.heaps.tileHeapBytes + 64 * rhi::ReservedTileSizeInBytes);
		EXPECT_EQ(mapped.heaps.reservedTextureCount, before.heaps.reservedTextureCount + 1);

		// mip 1(512²)を緑で埋めて読み戻す。
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(texture, 1) };
		const rhi::BufferHandle upload{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ReservedUpload" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ReservedReadback" }) };
		uint8_t* const source{ static_cast<uint8_t*>(Device().GetMappedAddress(upload)) };
		const uint8_t green[4]{ 0, 255, 0, 255 };
		for (uint32_t y{ 0 }; y < layout.numRows; ++y)
		{
			for (uint32_t x{ 0 }; x < 512; ++x)
			{
				std::memcpy(source + y * layout.rowPitchInBytes + x * 4, green, 4);
			}
		}
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
			{
				// 予約テクスチャは COMMON 固定(同時アクセス)= レイアウト遷移なし。同じキューのコピー間はグローバルバリア。
				context.CopyBufferToTexture(texture, 1, 0, upload, 0);
				context.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopySrc);
				context.CopyTextureToBuffer(readback, 0, texture, 1, 0);
			});
		const uint8_t* const result{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		const auto expectGreen = [&](const uint32_t x, const uint32_t y)
			{
				const uint8_t* const pixel{ result + y * layout.rowPitchInBytes + x * 4 };
				EXPECT_EQ(pixel[0], 0u) << "(" << x << "," << y << ")";
				EXPECT_EQ(pixel[1], 255u) << "(" << x << "," << y << ")";
			};
		expectGreen(0, 0);
		expectGreen(511, 0);
		expectGreen(300, 511); // タイル境界をまたいだ位置

		// アンマップ(このテストでは GPU 完了済みなので即時でよい)。
		const rhi::ReservedTileMapping unmap[]{ { .mip = 1 } };
		Device().UpdateReservedTextureMappings(rhi::CommandQueueType::Graphics, texture, unmap);
		const rhi::VideoMemoryBreakdown unmapped{ Device().CollectVideoMemoryBreakdown() };
		EXPECT_EQ(unmapped.Category(rhi::VideoMemoryCategory::ReadOnlyTexture).allocatedBytes,
			before.Category(rhi::VideoMemoryCategory::ReadOnlyTexture).allocatedBytes
				+ static_cast<uint64_t>(tiling.packedTileCount) * rhi::ReservedTileSizeInBytes);

		Device().WaitIdle();
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(upload);
		Device().DestroyTexture(texture);
		Device().DestroyHeap(heap);
	}

	// コピーキューでマップ + コピーし、描画キューはフェンス待ち(WaitGpu)だけで読める(レイアウト遷移なし)。
	TEST_F(RhiTest, ReservedTextureCopyQueueUploadIsVisibleOnGraphicsQueue)
	{
		const rhi::TextureHandle texture{ CreateReservedRgba(Device()) };
		ASSERT_TRUE(texture.IsValid());
		const rhi::ReservedTextureTiling& tiling{ Device().GetReservedTextureTiling(texture) };
		const rhi::HeapHandle heap{ Device().CreateTileHeap(64 * rhi::ReservedTileSizeInBytes, u8"ReservedCopyQueueTiles") };
		ASSERT_TRUE(heap.IsValid());
		const rhi::ReservedTileMapping mapping{ .mip = 2, .heap = heap, .heapTileOffset = 0 };
		Device().UpdateReservedTextureMappings(rhi::CommandQueueType::Copy, texture, Span<const rhi::ReservedTileMapping>{ &mapping, 1 });
		EXPECT_EQ(tiling.MipTileCount(2), 4u);

		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(texture, 2) };
		const rhi::BufferHandle upload{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ReservedCopyQueueUpload" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ReservedCopyQueueReadback" }) };
		std::memset(Device().GetMappedAddress(upload), 0x7B, layout.totalBytes);

		rhi::CommandContext* const copy{ Device().AcquireContext(rhi::CommandQueueType::Copy) };
		copy->CopyBufferToTexture(texture, 2, 0, upload, 0);
		rhi::CommandContext* copyContexts[]{ copy };
		const rhi::SyncPoint copied{ Device().GetQueue(rhi::CommandQueueType::Copy).Submit(copyContexts) };

		Device().GetQueue(rhi::CommandQueueType::Graphics).WaitGpu(copied);
		rhi::CommandContext* const graphics{ Device().AcquireContext(rhi::CommandQueueType::Graphics) };
		graphics->CopyTextureToBuffer(readback, 0, texture, 2, 0);
		rhi::CommandContext* graphicsContexts[]{ graphics };
		(void)Device().GetQueue(rhi::CommandQueueType::Graphics).Submit(graphicsContexts);
		Device().WaitIdle();

		const uint8_t* const result{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_EQ(result[0], 0x7Bu);
		EXPECT_EQ(result[layout.rowPitchInBytes * (layout.numRows - 1) + layout.rowSizeInBytes - 1], 0x7Bu);

		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(upload);
		Device().DestroyTexture(texture);
		Device().DestroyHeap(heap);
	}
}
