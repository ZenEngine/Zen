#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/VolumetricCloudsFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>

// Exercise static NDF, grid publication, settings invalidation and grid on/off through the GPU graph.
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	TEST(CloudPipeline, StaticWeatherSettingsChangesAndGridToggle)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"CloudPipelineTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.VisBuffer 1");
			(void)console.Execute(u8"r.AA 0");
			(void)console.Execute(u8"r.VolumetricClouds 1");
            (void)console.Execute(u8"r.VolumetricFog 0");
            (void)console.Execute(u8"r.VolumetricClouds.SunGridSlices 8");
            (void)console.Execute(u8"r.VolumetricClouds.ResolutionDivisor 2");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.SSR 0");

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

            VolumetricCloudsParams clouds{};
            clouds.weather.evolutionSpeed = 0;
            clouds.settings.shadowResolution = 64;
            scene.GetVolumetricCloudsFeature().SetParameters(clouds);
            scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

			constexpr uint32_t kWidth{ 160 };
			constexpr uint32_t kHeight{ 96 };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
			constexpr uint32_t kRowPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
			constexpr uint32_t kFrameBytes{ kRowPitch * kHeight };
			constexpr uint32_t kFrames{ 18 }; // Multiple complete grid cycles, then a settings change and cache toggle.
			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
				.sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"CloudReadback" }) };

			rhi::SyncPoint lastSync{};
            uint32_t ndfGenerationCount=0;
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				if (frame == 5) {
                    clouds.weather.coverageBias += 0.05f;
                    scene.GetVolumetricCloudsFeature().SetParameters(clouds);
                }
                if (frame == 8) {
                    clouds.settings.extinction *= 1.5f;
                    scene.GetVolumetricCloudsFeature().SetParameters(clouds);
                }
                if (frame == 12) (void)console.Execute(u8"r.VolumetricClouds.SunGrid 0");
                if (frame == 14) (void)console.Execute(u8"r.VolumetricClouds.SunGrid 1");
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();

				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetViewTransforms(worldToView, viewToClip);
				view.SetViewId(1);
				view.SetNearPlane(0.1f);
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				view.SetSettings(viewSettings);
				view.SetFrameIndex(frame);

				PerViewConstants perView{};
				perView.viewProj = view.GetViewProj();
				perView.invViewProj = view.GetViewProj().InverseFast();
				perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, -2.0f };
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = frame;
				const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);

				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1)) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"CloudReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
						.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData { RGTextureSRV color{}; };
				graph.AddComputePass<CopyData>(u8"CloudImageCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, frame, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, frame * kFrameBytes, registry.GetTexture(color), 0, 0);
					});
				graph.Compile();
                RenderGraphDebugSnapshot snapshot{};
                graph.BuildDebugSnapshot(snapshot);
                bool march=false, cached=false;
                std::string sampledNdf,bakedNdf;
                for(const auto& pass:snapshot.passes) {
                    if(pass.culled) continue;
                    const std::string name{AsChar(pass.name.c_str())};
                    if(name=="CloudNdfGenerate") ++ndfGenerationCount;
                    if(name=="CloudRayMarching") march=true;
                    for(const auto& access:pass.accesses) {
                        const std::string resource{AsChar(access.resourceName.c_str())};
                        if(name=="CloudRayMarching" && resource.starts_with("CloudSunGrid")) cached=true;
                        if(name=="CloudRayMarching" && resource.starts_with("CloudNdfA")) sampledNdf=resource;
                        if(name=="CloudSunDensityGrid" && resource.starts_with("CloudNdfA")) bakedNdf=resource;
                    }
                }
                if(frame>=1) EXPECT_TRUE(march) << frame;
                if(frame==4 || frame==11 || frame==17) {
                    EXPECT_TRUE(cached) << frame;
                    EXPECT_EQ(sampledNdf,bakedNdf) << "Completed grid must publish matching NDF, frame " << frame;
                }
                if(frame==5 || frame==8 || frame==12 || frame==14) EXPECT_FALSE(cached) << frame;

				lastSync = graph.Execute();
				system.GetDevice().EndFrame();
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();

			const auto meanLuma{ [&](const uint32_t frame) {
				const uint8_t* base{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) + frame * kFrameBytes };
				double sum{ 0.0 };
				for (uint32_t y = 0; y < kHeight; ++y)
				{
					for (uint32_t x = 0; x < kWidth; ++x)
					{
						const uint8_t* px{ base + static_cast<size_t>(y) * kRowPitch + static_cast<size_t>(x) * 4 };
						sum += (px[0] + px[1] + px[2]) / 255.0;
					}
				}
				return sum / (3.0 * kWidth * kHeight);
			} };
            EXPECT_EQ(ndfGenerationCount,2u); // Initial weather and the coverage change only.
            for (uint32_t frame=0;frame<kFrames;++frame) {
                EXPECT_GT(meanLuma(frame),1e-4) << frame; // No black output through transitions.
                EXPECT_LT(meanLuma(frame),0.99) << frame;
            }
            (void)console.Execute(u8"r.VolumetricFog 1");
            (void)console.Execute(u8"r.VolumetricClouds.SunGridSlices 2");
            (void)console.Execute(u8"r.VolumetricClouds.ResolutionDivisor 4");

			system.GetDevice().DestroyBuffer(readback);
			system.GetDevice().WaitIdle();
			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) { continue; }
				ADD_FAILURE() << text;
			}
		}
	}
}
