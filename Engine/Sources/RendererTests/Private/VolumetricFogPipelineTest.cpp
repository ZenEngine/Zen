#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/VolumetricFogFeature.h>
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

// Volumetric Fog(Docs/Design/VolumetricFog.md)を実パイプラインで回すスモークテスト:
//  - 空シーン(メッシュ無し)+ 太陽 + 大域フォグで、フォグ ON の画像が OFF より明るく(in-scatter)、
//    検証レイヤのエラーが無い(3D テクスチャ/履歴/合成の状態遷移)。
//  - 2 フレーム目(履歴あり)も走る(時間再投影の経路)。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	TEST(VolumetricFogPipeline, FogAddsInScatterWithoutValidationErrors)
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
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"VolumetricFogTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.VisBuffer 1");
			(void)console.Execute(u8"r.AA 0");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.SSR 0");

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

			VolumetricFogParams fog{};
			fog.density = 0.05f;      // 濃いめ(500m で e^-25 = ほぼ不透明)
			fog.heightFalloff = 0.0f; // 一様
			fog.maxDistance = 200.0f;
			scene.GetVolumetricFogFeature().SetParameters(fog);

			constexpr uint32_t kWidth{ 320 };
			constexpr uint32_t kHeight{ 180 };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
			constexpr uint32_t kRowPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
			constexpr uint32_t kFrameBytes{ kRowPitch * kHeight };
			constexpr uint32_t kFrames{ 3 }; // 0 = フォグ OFF、1..2 = ON(2 は履歴あり)
			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
				.sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"FogReadback" }) };

			rhi::SyncPoint lastSync{};
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				(void)console.Execute(frame == 0 ? u8"r.VolumetricFog 0" : u8"r.VolumetricFog 1");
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
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FogReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
						.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData { RGTextureSRV color{}; };
				graph.AddComputePass<CopyData>(u8"FogImageCopy",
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
			const double off{ meanLuma(0) };
			const double on1{ meanLuma(1) };
			const double on2{ meanLuma(2) };
			EXPECT_GT(on1, off + 1e-4) << "フォグ ON で in-scatter が乗ること(off=" << off << " on=" << on1 << ")";
			EXPECT_GT(on2, off + 1e-4) << "履歴ありフレームでも in-scatter が残ること";
			EXPECT_NEAR(on2, on1, (std::max)(on1 * 0.5, 1e-3)) << "時間再投影で発散/消失しないこと";

			(void)console.Execute(u8"r.VolumetricFog 1");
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
