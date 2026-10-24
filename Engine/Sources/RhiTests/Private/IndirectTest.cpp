#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnCore/Math/Color.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include "TestImage.h"
#include <cstring>

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		const LinearColor kBlack{ 0.0f, 0.0f, 0.0f, 1.0f };

		// D3D12の間接引数レイアウトに一致させること。
		struct DrawArgs { uint32_t vertexCount, instanceCount, startVertex, startInstance; };
		struct DrawIndexedArgs { uint32_t indexCount, instanceCount, startIndex; int32_t baseVertex; uint32_t startInstance; };
		struct DispatchArgs { uint32_t x, y, z; };

		struct GeomPush { uint32_t vbIndex{ 0 }; uint32_t vbOffset{ 0 }; uint32_t _pad0[2]{}; float pushColor[4]{}; uint32_t discardWidth{ 0 }; };
		struct ComputePush { uint32_t uavIndex{ 0 }; uint32_t srvIndex{ 0 }; uint32_t width{ 0 }; uint32_t height{ 0 }; uint32_t arrayLayer{ 0 }; uint32_t addValue{ 0 }; };
		struct Vertex { float pos[2]; float color[4]; };

		// 内容をアップロードしたGPU専用バッファを作る(指定usage)。
		template<typename T>
		[[nodiscard]] rhi::BufferHandle MakeGpuBuffer(RhiTest& test, rhi::Device& device, const T& data, rhi::BufferUsage usage, const char* name)
		{
			const rhi::BufferHandle gpu{ device.CreateBuffer({ .sizeInBytes = sizeof(T),
				.usage = usage | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly, .debugName = reinterpret_cast<const char8_t*>(name) }) };
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = sizeof(T),
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"IndirectStaging" }) };
			std::memcpy(device.GetMappedAddress(staging), &data, sizeof(T));
			test.SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(gpu, 0, staging, 0, sizeof(T));
					ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::IndirectArgs);
				});
			device.DestroyBuffer(staging);
			return gpu;
		}
	}

	// ExecuteIndirectでの非インデックス描画。
	TEST_F(RhiTest, DrawIndirect)
	{
		const DrawArgs args{ 3, 1, 0, 0 };
		const rhi::BufferHandle argsBuffer{ MakeGpuBuffer(*this, Device(), args, rhi::BufferUsage::Indirect, "DrawArgs") };
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "DrawIndirect") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsColor), AsBytes(shaders::g_PsColor), "DrawIndirectPSO") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.DrawIndirect(argsBuffer, 0, 1);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		EXPECT_GT(image.PixelAt(kSize / 2, kSize / 2)[0] + image.PixelAt(kSize / 2, kSize / 2)[1] + image.PixelAt(kSize / 2, kSize / 2)[2], 0);
		EXPECT_EQ(image.PixelAt(2, 2)[0], 0u);
		SaveArtifact(image, "indirect_draw.png");

		Device().DestroyBuffer(argsBuffer);
		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// ExecuteIndirectでのインデックス描画。
	TEST_F(RhiTest, DrawIndexedIndirect)
	{
		const Vertex verts[4]{
			{ { -0.7f,  0.7f }, { 0, 1, 0, 1 } }, { {  0.7f,  0.7f }, { 0, 1, 0, 1 } },
			{ { -0.7f, -0.7f }, { 0, 1, 0, 1 } }, { {  0.7f, -0.7f }, { 0, 1, 0, 1 } } };
		const uint16_t indices[6]{ 0, 1, 2, 2, 1, 3 };

		const rhi::BufferHandle vb{ Device().CreateBuffer({ .sizeInBytes = sizeof(verts),
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Upload, .debugName = u8"IndVB" }) };
		std::memcpy(Device().GetMappedAddress(vb), verts, sizeof(verts));
		const rhi::BufferHandle ib{ Device().CreateBuffer({ .sizeInBytes = sizeof(indices),
			.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Upload, .debugName = u8"IndIB" }) };
		std::memcpy(Device().GetMappedAddress(ib), indices, sizeof(indices));

		const DrawIndexedArgs args{ 6, 1, 0, 0, 0 };
		const rhi::BufferHandle argsBuffer{ MakeGpuBuffer(*this, Device(), args, rhi::BufferUsage::Indirect, "DrawIdxArgs") };
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "DrawIndexedIndirect") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsPull), AsBytes(shaders::g_PsColor), "DrawIdxIndPSO") };
		GeomPush push{}; push.vbIndex = Device().GetSrvIndex(vb);

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.SetIndexBuffer(Device().GetGpuAddress(ib), sizeof(indices), rhi::IndexFormat::Uint16);
				ctx.DrawIndexedIndirect(argsBuffer, 0, 1);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		EXPECT_NEAR(image.PixelAt(kSize / 2, kSize / 2)[1], 255, 1);
		SaveArtifact(image, "indirect_draw_indexed.png");

		Device().DestroyBuffer(vb);
		Device().DestroyBuffer(ib);
		Device().DestroyBuffer(argsBuffer);
		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// ExecuteIndirectでのディスパッチ。
	TEST_F(RhiTest, DispatchIndirect)
	{
		constexpr uint32_t kCount{ 256 };
		constexpr uint32_t kAdd{ 7 };
		const uint32_t groups{ (kCount + 63) / 64 };

		const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"DispInd" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"DispIndRb" }) };
		const rhi::BufferHandle zero{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"DispIndZero" }) };
		std::memset(Device().GetMappedAddress(zero), 0, 16);

		const DispatchArgs args{ groups, 1, 1 };
		const rhi::BufferHandle argsBuffer{ MakeGpuBuffer(*this, Device(), args, rhi::BufferUsage::Indirect, "DispArgs") };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAtomics), .debugName = u8"DispIndPSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(buffer); push.width = kCount; push.addValue = kAdd;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(buffer, 0, zero, 0, 16);
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.DispatchIndirect(argsBuffer, 0);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				ctx.CopyBuffer(readback, 0, buffer, 0, 16);
			});

		const uint32_t result{ *static_cast<const uint32_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_EQ(result, kCount * kAdd);

		Device().DestroyBuffer(buffer);
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(zero);
		Device().DestroyBuffer(argsBuffer);
		Device().DestroyPipeline(pso);
	}
}
