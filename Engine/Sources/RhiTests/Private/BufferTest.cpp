#include "RhiTestFixture.h"
#include <cstdint>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <cstring>
#include <numeric>
#include <vector>

namespace zen::test
{
	// Upload → GpuOnly → Readback のコピー往復で内容が保たれること。
	TEST_F(RhiTest, BufferCopyRoundTrip)
	{
		constexpr uint64_t kSize{ 4096 };

		std::vector<uint8_t> source(kSize);
		std::iota(source.begin(), source.end(), 0); // 0,1,2,... (mod 256)

		// アップロードバッファに書く。
		const rhi::BufferHandle upload{ Device().CreateBuffer({
			.sizeInBytes = kSize,
			.usage = rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::Upload,
			.debugName = u8"BufferTest.Upload" }) };
		std::memcpy(Device().GetMappedAddress(upload), source.data(), kSize);

		// GPU専用バッファ。
		const rhi::BufferHandle gpu{ Device().CreateBuffer({
			.sizeInBytes = kSize,
			.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"BufferTest.Gpu" }) };

		// リードバックバッファ。
		const rhi::BufferHandle readback{ Device().CreateBuffer({
			.sizeInBytes = kSize,
			.usage = rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::Readback,
			.debugName = u8"BufferTest.Readback" }) };

		// upload -> gpu -> readback。
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
			{
				context.CopyBuffer(gpu, 0, upload, 0, kSize);
				context.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopySrc);
				context.CopyBuffer(readback, 0, gpu, 0, kSize);
			});

		const uint8_t* result{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_EQ(std::memcmp(result, source.data(), kSize), 0);

		Device().DestroyBuffer(upload);
		Device().DestroyBuffer(gpu);
		Device().DestroyBuffer(readback);
	}
}
