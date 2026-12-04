#include "Post/TaaPass.h"
#include "Post/TemporalAntiAliasingPass.h"
#include "TestBenchDevice.h"
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TemporalJitter.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 計測(opt-in。合否なし): 1920×1080 で従来の resolve(r.TAA.Method 0)と既定の TAA(シャープンなし / あり)の GPU 時間を交互に測る。
// 動かし方: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=TemporalAntiAliasingPerformance.*
// 入力は一様でない色(ハッシュのノイズ)・2 段の深度・動く帯の velocity(ディスオクルージョンの経路も通る)。検証なしのデバイス
// (CreateBenchDevice)。合否は TemporalAntiAliasingTest(検証あり)が見る。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kWidth{ 1920 };
		constexpr uint32_t kHeight{ 1080 };
		constexpr float kNear{ 0.1f };
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		[[nodiscard]] uint16_t ToHalf(float value)
		{
			union { float f; uint32_t u; } bits{ value };
			const uint32_t sign{ (bits.u >> 16) & 0x8000 };
			const int32_t exponent{ static_cast<int32_t>((bits.u >> 23) & 0xFF) - 127 + 15 };
			const uint32_t mantissa{ (bits.u >> 13) & 0x3FF };
			if (exponent <= 0) { return static_cast<uint16_t>(sign); }
			if (exponent >= 31) { return static_cast<uint16_t>(sign | 0x7BFF); }
			return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | mantissa);
		}

		[[nodiscard]] rhi::TextureHandle Upload(rhi::Device& device, rhi::TextureFormat format, const void* texels, uint32_t bytesPerPixel)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kWidth;
			desc.height = kHeight;
			desc.format = format;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"TaaBenchInput";
			const rhi::TextureHandle texture{ device.CreateTexture(desc) };
			const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(texture, 0) };
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"TaaBenchStaging" }) };
			uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
			for (uint32_t y{ 0 }; y < kHeight; ++y)
			{
				std::memcpy(mapped + y * layout.rowPitchInBytes, static_cast<const uint8_t*>(texels) + static_cast<size_t>(y) * kWidth * bytesPerPixel,
					static_cast<size_t>(kWidth) * bytesPerPixel);
			}
			rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
			context->CopyBufferToTexture(texture, 0, 0, staging, 0);
			context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
			rhi::CommandContext* contexts[]{ context };
			device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			device.DestroyBuffer(staging);
			return texture;
		}
	}

	TEST(TemporalAntiAliasingPerformance, DISABLED_CompareResolveCostAt1080p)
	{
		const std::unique_ptr<rhi::Device> device{ CreateBenchDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderGraphResourcePool pool{ *device };
		ShaderLibrary shaders{};
		PsoCache psoCache{ *device };
		RenderGraphProfiler profiler{ *device };
		TaaPass legacy{ *device, shaders, psoCache };
		TemporalAntiAliasingPass current{ *device, shaders, psoCache };
		HistoryTexture legacyHistory{ *device, u8"TaaBenchLegacy" };
		HistoryTexture colorHistory{ *device, u8"TaaBenchColor" };
		HistoryTexture accumulationHistory{ *device, u8"TaaBenchAccumulation", rhi::PipelineAccess::SrvCompute };

		std::vector<uint16_t> color(static_cast<size_t>(kWidth) * kHeight * 4);
		std::vector<float> depth(static_cast<size_t>(kWidth) * kHeight);
		std::vector<uint16_t> velocity(static_cast<size_t>(kWidth) * kHeight * 2, 0);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				const size_t i{ static_cast<size_t>(y) * kWidth + x };
				const uint32_t hash{ (x * 73856093u) ^ (y * 19349663u) };
				const float v{ static_cast<float>(hash % 1000u) / 1000.0f };
				color[i * 4 + 0] = ToHalf(v);
				color[i * 4 + 1] = ToHalf(v * 0.8f);
				color[i * 4 + 2] = ToHalf(v * 0.6f);
				color[i * 4 + 3] = ToHalf(1.0f);
				const bool band{ x >= 600 && x < 1100 };
				depth[i] = kNear / (band ? 3.0f : 40.0f);
				if (band)
				{
					velocity[i * 2 + 0] = ToHalf(4.0f / static_cast<float>(kWidth));
				}
			}
		}
		const rhi::TextureHandle colorTexture{ Upload(*device, rhi::TextureFormat::R16G16B16A16_Float, color.data(), 8) };
		const rhi::TextureHandle depthTexture{ Upload(*device, rhi::TextureFormat::R32_Float, depth.data(), 4) };
		const rhi::TextureHandle velocityTexture{ Upload(*device, rhi::TextureFormat::R16G16_Float, velocity.data(), 4) };
		const uint64_t rowPitch{ static_cast<uint64_t>(kWidth) * 8 };
		const rhi::BufferHandle readback{ device->CreateBuffer({ .sizeInBytes = rowPitch * kHeight,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"TaaBenchReadback" }) };

		// 方式: 0 = 従来、1 = 既定(シャープンなし)、2 = 既定 + シャープン。16 フレームずつ交互に回し、各ブロックの後半だけ集計する
		// (パスの時間の回収は数フレーム遅れるので、前半には前の方式の値が混ざる)。
		std::vector<double> samples[3]{};
		constexpr const char* kPassNames[4]{ "TaaClear", "TaaPrepare", "TaaResolve", "TaaSharpen" };
		std::vector<double> passSamples[4]{}; // 既定 + シャープンのブロックのパスごとの内訳
		uint64_t frame{ 0 };
		for (uint32_t block{ 0 }; block < 24; ++block)
		{
			const uint32_t method{ block % 3 };
			for (uint32_t i{ 0 }; i < 16; ++i, ++frame)
			{
				device->BeginFrame();
				profiler.BeginFrame();
				double total{ 0.0 };
				for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
				{
					const char* name{ AsChar(timing.passName.c_str()) };
					if (std::strncmp(name, "Taa", 3) == 0 || std::strcmp(name, "Passes.TaaResolve") == 0)
					{
						total += timing.milliseconds;
					}
					for (uint32_t p{ 0 }; p < 4; ++p)
					{
						if (method == 2 && i >= 8 && std::strcmp(name, kPassNames[p]) == 0)
						{
							passSamples[p].push_back(timing.milliseconds);
						}
					}
				}
				if (i >= 8)
				{
					samples[method].push_back(total);
				}
				{
					RenderView view{};
					view.SetDimensions(kWidth, kHeight);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f,
						static_cast<float>(kWidth) / static_cast<float>(kHeight), kNear));
					view.SetNearPlane(kNear);
					view.SetPrevViewProj(view.GetViewProj());
					view.SetFrameIndex(frame);
					const TemporalJitterPixels jitter{ HaltonJitterPixels(frame, 8) };
					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = static_cast<uint32_t>(frame);
					perView.jitter = Vector2f{ jitter.x * 2.0f / static_cast<float>(kWidth), jitter.y * 2.0f / static_cast<float>(kHeight) };
					perView.manualExposure = 1.0f;
					const rhi::TransientAllocation viewConstants{ device->AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ *device, pool, &profiler };
					const auto import = [&](const char8_t* name, rhi::TextureHandle texture)
					{
						return graph.ImportTexture(name, texture, device->GetTextureDesc(texture), rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					const RGTextureHandle colorHandle{ import(u8"TaaBenchColor", colorTexture) };
					const RGTextureHandle depthHandle{ import(u8"TaaBenchDepth", depthTexture) };
					const RGTextureHandle velocityHandle{ import(u8"TaaBenchVelocity", velocityTexture) };
					RGTextureHandle output{};
					if (method == 0)
					{
						output = legacy.AddPass(graph, colorHandle, depthHandle, velocityHandle, view, legacyHistory, TaaSettings{});
					}
					else
					{
						TemporalAntiAliasingInputs inputs{};
						inputs.sceneColor = colorHandle;
						inputs.sceneDepth = depthHandle;
						inputs.velocity = velocityHandle;
						TemporalAntiAliasingSettings settings{};
						settings.sharpness = method == 2 ? 0.25f : 0.0f;
						output = current.AddPasses(graph, inputs, view, colorHistory, accumulationHistory, settings);
					}
					// 出力を読み戻しへ写す(書き手が cull されないように。この写しは集計に入れない)。
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"TaaBenchReadback", readback, device->GetBufferDesc(readback),
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData { RGTextureSRV source{}; };
					graph.AddComputePass<CopyData>(u8"BenchReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.source = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, output](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(output), 0, 0);
						});
					graph.Compile();
					device->WaitCpu(graph.Execute());
				}
				device->EndFrame();
			}
		}
		device->WaitIdle();
		const char* const names[3]{ "legacy (r.TAA.Method 0)", "new, no sharpen", "new + RCAS" };
		for (uint32_t method{ 0 }; method < 3; ++method)
		{
			std::vector<double>& s{ samples[method] };
			std::sort(s.begin(), s.end());
			const double median{ s.empty() ? 0.0 : s[s.size() / 2] };
			const double p90{ s.empty() ? 0.0 : s[(s.size() * 9) / 10] };
			std::printf("[taa perf] 1920x1080 %-24s median %.3f ms / p90 %.3f ms (%zu samples)\n", names[method], median, p90, s.size());
		}
		for (uint32_t p{ 0 }; p < 4; ++p)
		{
			std::vector<double>& s{ passSamples[p] };
			std::sort(s.begin(), s.end());
			std::printf("[taa perf]   %-12s median %.3f ms\n", kPassNames[p], s.empty() ? 0.0 : s[s.size() / 2]);
		}
		device->DestroyBuffer(readback);
		device->DestroyTexture(colorTexture);
		device->DestroyTexture(depthTexture);
		device->DestroyTexture(velocityTexture);
	}
}
