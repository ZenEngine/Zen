#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/VolumetricFogVolumeTest.CsFogVolumeTestSample.g.h>
#include <gtest/gtest.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// Volumetric Fog の積分済みボリュームの読み方(ZnShaders.Shading.VolumetricFogVolume)。書き手の契約は
// 「integrated[s] = 境界 s+1(スライス s の終端)までの累積」なので、境界 b の霧はテクセル (b − 0.5)/N で読む。
// スライス座標 b/N のまま読むと半スライスぶん奥(= 霧が多い)の値になり、霧の手前の面にも 1 枚分の霧が乗る。
// ボリュームに integrated[s] = s + 1 を書くと、正しい読み方では境界 b でちょうど b が返る。
namespace zen::test
{
	TEST(VolumetricFogVolume, SamplingAtSliceBoundaryReturnsAccumulationUpToThatBoundary)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
			.rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			RenderGraphResourcePool pool{ *device };
			ShaderLibrary shaders{};
			PsoCache psoCache{ *device };
			rhi::ComputePipelineDesc fillDesc{};
			fillDesc.computeShader = shaders.GetBytecode("Passes.VolumetricFogVolumeTest", "CsFogVolumeTestFill");
			fillDesc.debugName = u8"FogVolumeTestFill";
			const rhi::PipelineHandle fill{ psoCache.GetOrCreate(fillDesc) };
			rhi::ComputePipelineDesc sampleDesc{};
			sampleDesc.computeShader = shaders.GetBytecode("Passes.VolumetricFogVolumeTest", "CsFogVolumeTestSample");
			sampleDesc.debugName = u8"FogVolumeTestSample";
			const rhi::PipelineHandle sample{ psoCache.GetOrCreate(sampleDesc) };
			ASSERT_TRUE(fill.IsValid());
			ASSERT_TRUE(sample.IsValid());

			constexpr uint32_t kSlices{ 64 };
			constexpr float kFogNear{ 0.5f }; // VolumetricFogPass::kFogNearMeters
			constexpr float kFogFar{ 200.0f };
			// 境界座標 b に当たる視線距離(指数分布の逆)。b = 0(手前)・0.5・1・境界ちょうど・境界の間・N(最遠)。
			const float boundaries[]{ 0.0f, 0.25f, 0.5f, 1.0f, 2.0f, 2.5f, 10.0f, 31.75f, 63.0f, 64.0f };
			std::vector<float> viewZs{};
			for (const float b : boundaries)
			{
				viewZs.push_back(kFogNear * std::exp(b / float(kSlices) * std::log(kFogFar / kFogNear)));
			}
			viewZs.push_back(0.1f);  // fogNear より手前 = 霧なし(b = 0)
			viewZs.push_back(1.0e4f); // fogFar より奥 = 最終境界(b = N)
			const uint32_t count{ static_cast<uint32_t>(viewZs.size()) };

			const rhi::BufferHandle viewZBuffer{ device->CreateBuffer({ .sizeInBytes = count * sizeof(float),
				.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"FogVolumeTestViewZ" }) };
			std::memcpy(device->GetMappedAddress(viewZBuffer), viewZs.data(), count * sizeof(float));
			const rhi::BufferDesc resultDesc{ .sizeInBytes = count * 16u,
				.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly,
				.debugName = u8"FogVolumeTestResult" };
			const rhi::BufferHandle resultBuffer{ device->CreateBuffer(resultDesc) };
			const rhi::BufferDesc readbackDesc{ .sizeInBytes = count * 16u, .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"FogVolumeTestReadback" };
			const rhi::BufferHandle readback{ device->CreateBuffer(readbackDesc) };

			using Constants = generated::targets::windows_dx12::gFogVolumeTestCB;
			Constants base{};
			base.viewZSrv = device->GetSrvIndex(viewZBuffer);
			base.count = count;
			base.fogFar = kFogFar;

			device->BeginFrame();
			{
				RenderGraph graph{ *device, pool };
				rhi::TextureDesc volumeDesc{};
				volumeDesc.width = 1;
				volumeDesc.height = 1;
				volumeDesc.depthOrArraySize = static_cast<uint16_t>(kSlices);
				volumeDesc.dimension = rhi::TextureDimension::Texture3D;
				volumeDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
				volumeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				const RGTextureHandle volume{ graph.CreateTexture(u8"FogVolumeTestVolume", volumeDesc) };
				const RGBufferHandle result{ graph.ImportBuffer(u8"FogVolumeTestResult", resultBuffer, resultDesc,
					rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FogVolumeTestReadback", readback, readbackDesc,
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				rhi::Device* const devicePtr{ device.get() };

				struct FillData final { RGTextureUAV volume{}; };
				(void)graph.AddComputePass<FillData>(u8"FogVolumeTestFill",
					[&](ComputePassBuilder& builder, FillData& data)
					{
						data.volume = builder.Write(graph.CreateUAV(volume));
					},
					[devicePtr, fill, base](const RenderGraphRegistry& registry, const FillData& data, rhi::CommandContext& ctx) mutable
					{
						base.volumeUav = registry.GetUavIndex(data.volume);
						ctx.SetPipeline(fill);
						UploadPassConstants(*devicePtr, ctx, base);
						ctx.Dispatch(1, 1, 1);
					});
				struct SampleData final { RGTextureSRV volume{}; RGBufferWriteAccess result{}; };
				(void)graph.AddComputePass<SampleData>(u8"FogVolumeTestSample",
					[&](ComputePassBuilder& builder, SampleData& data)
					{
						data.volume = builder.Read(graph.CreateSRV(volume), rhi::PipelineAccess::SrvCompute);
						data.result = builder.Write(result, rhi::PipelineAccess::UavCompute);
					},
					[devicePtr, sample, base, count](const RenderGraphRegistry& registry, const SampleData& data, rhi::CommandContext& ctx) mutable
					{
						base.volumeSrv = registry.GetSrvIndex(data.volume);
						base.resultUav = registry.GetUavIndex(data.result);
						ctx.SetPipeline(sample);
						UploadPassConstants(*devicePtr, ctx, base);
						ctx.Dispatch((count + 63u) / 64u, 1, 1);
					});
				struct CopyData final { RGBufferReadAccess src{}; };
				(void)graph.AddComputePass<CopyData>(u8"FogVolumeTestCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.src = builder.Read(result, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, count](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.src), 0, count * 16u);
					});
				graph.Compile();
				device->WaitCpu(graph.Execute());
			}
			device->EndFrame();

			std::vector<float> results(static_cast<size_t>(count) * 4u);
			std::memcpy(results.data(), device->GetMappedAddress(readback), results.size() * sizeof(float));
			for (size_t i = 0; i < std::size(boundaries); ++i)
			{
				const float b{ boundaries[i] };
				std::printf("[fogvolume] 境界 %.2f → %.4f\n", b, results[i * 4]);
				// half の量子化(64 まで整数は厳密)とサンプラの補間の丸め。半スライスずれれば 0.5 ずれる。
				EXPECT_NEAR(results[i * 4], b, 0.02f) << "境界 " << b << " の累積が合わない(半スライスずれている?)";
			}
			EXPECT_NEAR(results[std::size(boundaries) * 4], 0.0f, 1.0e-3f) << "fogNear より手前は霧なし";
			EXPECT_NEAR(results[(std::size(boundaries) + 1) * 4], float(kSlices), 0.02f) << "fogFar より奥は最終境界";

			device->DestroyBuffer(readback);
			device->DestroyBuffer(resultBuffer);
			device->DestroyBuffer(viewZBuffer);
			device->WaitIdle();
		}
		for (const String& message : device->DrainValidationMessages())
		{
			const char* text{ AsChar(message.c_str()) };
			if (std::strstr(text, "WARNING") != nullptr) { continue; }
			ADD_FAILURE() << text;
		}
	}
}
