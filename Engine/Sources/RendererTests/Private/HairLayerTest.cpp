#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/HairLayerTest.CsHairLayerInsert.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

// 髪の層の挿入の土台(Docs/Design/StrandHair.md §4.4): グループ共有メモリ上の 64bit 値へ InterlockedMax で
// 挿入ソートできること(この機種・このシェーダコンパイラで使えるか、結果が挿入の順に依らないか)。
namespace zen::test
{
	namespace
	{
		using HairLayerTestConstants = generated::targets::windows_dx12::gHairLayerTestCB;
		constexpr uint32_t kThreads{ 256 };
		constexpr uint32_t kLayers{ 8 };
	}

	TEST(HairLayerTest, GroupSharedInterlockedMax64KeepsTheTopLayersSorted)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
			.rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		auto pool{ std::make_unique<RenderGraphResourcePool>(*device) };
		ShaderLibrary shaders{};
		auto psoCache{ std::make_unique<PsoCache>(*device) };
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.HairLayerTest", "CsHairLayerInsert");
		desc.debugName = u8"HairLayerTestPipeline";
		const rhi::PipelineHandle pipeline{ psoCache->GetOrCreate(desc) };
		ASSERT_TRUE(pipeline.IsValid()) << "64bit のグループ共有アトミックを使う PSO を作れない(機能が無い・コンパイル失敗)";

		// 値: 上位 16bit = 順序の鍵(重複あり)、下位 = 中身(鍵が同じでも値は全部違う)。4 つに 1 つは 0(挿入しない)。
		std::vector<uint64_t> values(kThreads);
		uint32_t state{ 0x9E3779B9u };
		for (uint32_t i{ 0 }; i < kThreads; ++i)
		{
			state = state * 1664525u + 1013904223u;
			const uint64_t key{ (state >> 20) & 0x3FFu };
			values[i] = (i % 4 == 3) ? 0 : ((key << 48) | (static_cast<uint64_t>(state) << 8) | i);
		}
		std::vector<uint64_t> expected{ values };
		std::sort(expected.begin(), expected.end(), std::greater<uint64_t>{});
		expected.resize(kLayers);

		const size_t valueBytes{ values.size() * sizeof(uint64_t) };
		const size_t resultBytes{ kLayers * sizeof(uint64_t) };
		const rhi::BufferHandle valueBuffer{ device->CreateBuffer({ .sizeInBytes = valueBytes,
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairLayerTestValues" }) };
		{
			const rhi::BufferHandle staging{ device->CreateBuffer({ .sizeInBytes = valueBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairLayerTestStaging" }) };
			std::memcpy(device->GetMappedAddress(staging), values.data(), valueBytes);
			rhi::CommandContext* context{ device->AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(valueBuffer, 0, staging, 0, valueBytes);
			context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
			rhi::CommandContext* contexts[]{ context };
			device->WaitCpu(device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			device->DestroyBuffer(staging);
		}
		const rhi::BufferHandle readback{ device->CreateBuffer({ .sizeInBytes = resultBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairLayerTestReadback" }) };

		// 何回か走らせて、毎回同じ結果になること(挿入の順は毎回違い得る)。
		for (uint32_t run{ 0 }; run < 8; ++run)
		{
			device->BeginFrame();
			{
				RenderGraph graph{ *device, *pool };
				const RGBufferHandle valueHandle{ graph.ImportBuffer(u8"HairLayerTestValues", valueBuffer, device->GetBufferDesc(valueBuffer),
					rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
				rhi::BufferDesc resultDesc{};
				resultDesc.sizeInBytes = resultBytes;
				resultDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
				resultDesc.memory = rhi::MemoryAccess::GpuOnly;
				const RGBufferHandle resultHandle{ graph.CreateBuffer(u8"HairLayerTestResult", resultDesc) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HairLayerTestReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = resultBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct InsertData
				{
					RGBufferReadAccess values{};
					RGBufferWriteAccess result{};
				};
				graph.AddComputePass<InsertData>(u8"HairLayerTestInsert",
					[&](ComputePassBuilder& builder, InsertData& data)
					{
						data.values = builder.Read(valueHandle, rhi::PipelineAccess::SrvCompute);
						data.result = builder.Write(resultHandle, rhi::PipelineAccess::UavCompute);
					},
					[devicePtr = device.get(), pipeline](const RenderGraphRegistry& registry, const InsertData& data, rhi::CommandContext& ctx)
					{
						HairLayerTestConstants constants{};
						constants.valuesSrv = registry.GetSrvIndex(data.values);
						constants.resultUav = registry.GetUavIndex(data.result);
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*devicePtr, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					});
				struct CopyData
				{
					RGBufferReadAccess result{};
				};
				graph.AddComputePass<CopyData>(u8"HairLayerTestReadbackCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.result = builder.Read(resultHandle, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, resultBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.result), 0, resultBytes);
					});
				graph.Compile();
				device->WaitCpu(graph.Execute());
			}
			device->EndFrame();
			device->WaitIdle();

			std::vector<uint64_t> layers(kLayers);
			std::memcpy(layers.data(), device->GetMappedAddress(readback), resultBytes);
			for (uint32_t layer{ 0 }; layer < kLayers; ++layer)
			{
				EXPECT_EQ(layers[layer], expected[layer]) << "実行 " << run << " 層 " << layer;
			}
		}

		device->DestroyBuffer(readback);
		device->DestroyBuffer(valueBuffer);
		psoCache.reset();
		for (const String& message : device->DrainValidationMessages())
		{
			const char* text{ AsChar(message.c_str()) };
			if (std::strstr(text, "WARNING") != nullptr) { continue; }
			ADD_FAILURE() << text;
		}
	}
}
