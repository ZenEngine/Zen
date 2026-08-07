#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnCore/Math/Color.h>
#include "TestImage.h"
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstring>

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kOut{ 64 };
		const LinearColor kBlack{ 0.0f, 0.0f, 0.0f, 1.0f };
		struct SamplePush { uint32_t texIndex{ 0 }; uint32_t samplerSelect{ 0 }; };

		[[nodiscard]] TestImage FullscreenColor(RhiTest& test, rhi::Device& device, rhi::PipelineHandle pso,
			const SamplePush& push, rhi::GpuVirtualAddress frameCbv)
		{
			const rhi::TextureHandle out{ test.CreateColorTarget(kOut, kBlack, "BufViewOut") };
			test.SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = out, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = out, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					if (frameCbv != 0)
					{
						ctx.SetRootConstantBuffer(0, frameCbv); // b1
					}
					ctx.Draw(3);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = out, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});
			TestImage image{ test.ReadbackRgba8(out) };
			device.DestroyTexture(out);
			return image;
		}
	}

	// ルートCBV(b1 = slot 0)経由の定数バッファをPSで読み出す(SetRootConstantBuffer)。
	TEST_F(RhiTest, BufferViewConstant)
	{
		const float color[4]{ 0.25f, 0.5f, 0.75f, 1.0f };
		const rhi::BufferHandle cbv{ Device().CreateBuffer({ .sizeInBytes = sizeof(color),
			.usage = rhi::BufferUsage::Constant, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ViewCBV" }) };
		std::memcpy(Device().GetMappedAddress(cbv), color, sizeof(color));

		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsConstantColor), "ConstantPSO") };
		const TestImage image{ FullscreenColor(*this, Device(), pso, {}, Device().GetGpuAddress(cbv)) };

		const uint8_t* p{ image.PixelAt(kOut / 2, kOut / 2) };
		EXPECT_NEAR(p[0], 64, 2);   // 0.25*255
		EXPECT_NEAR(p[1], 128, 2);  // 0.5*255
		EXPECT_NEAR(p[2], 191, 2);  // 0.75*255
		SaveArtifact(image, "buffer_view_constant.png");

		Device().DestroyBuffer(cbv);
		Device().DestroyPipeline(pso);
	}

	// bindless ByteAddressBuffer(raw SRV)からfloat4を読み出す。
	TEST_F(RhiTest, BufferViewByteAddress)
	{
		const float color[4]{ 1.0f, 0.5f, 0.0f, 1.0f };
		const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = sizeof(color),
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ViewBAB" }) };
		std::memcpy(Device().GetMappedAddress(buffer), color, sizeof(color));

		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsByteAddress), "ByteAddressPSO") };
		const TestImage image{ FullscreenColor(*this, Device(), pso, { Device().GetSrvIndex(buffer), 0 }, 0) };

		const uint8_t* p{ image.PixelAt(kOut / 2, kOut / 2) };
		EXPECT_NEAR(p[0], 255, 1);
		EXPECT_NEAR(p[1], 128, 2);
		EXPECT_EQ(p[2], 0u);
		SaveArtifact(image, "buffer_view_byteaddress.png");

		Device().DestroyBuffer(buffer);
		Device().DestroyPipeline(pso);
	}
}
