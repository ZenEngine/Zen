#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <gtest/gtest.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

// async compute(r.SSAO.Async / r.Bloom.Async)の正しさ: D3D12 デバッグレイヤ Full で複数フレーム回し、
// キューをまたぐバリア/レイアウト(深度のラスタ専用状態 → compute SRV、UAV ピラミッド → グラフィックスの合成)に
// エラーが無いこと・宣言違反 0・FinalColor が出ることを、on/off 両方で確認する。SSAO は手法(r.SSAO.Method 0 = GTAO / 1 = 円形遮蔽物)の両方で回す。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	TEST(AsyncComputePipeline, SsaoAndBloomAsyncPassValidationAndProduceFinalColor)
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
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"AsyncComputePipelineTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.VisBuffer 1");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.AutoExposure 1");
			(void)console.Execute(u8"r.SSR 0");
			(void)console.Execute(u8"r.SSAO.Quality 2");
			(void)console.Execute(u8"r.DOF 2"); // Bloom ピラミッドの重なる相手
			(void)console.Execute(u8"r.AA 1");

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(sun, true); // 影あり = SSAO の重なる相手

			constexpr uint32_t kWidth{ 320 };
			constexpr uint32_t kHeight{ 180 };
			constexpr uint64_t kViewportId{ 13 };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };

			rhi::SyncPoint lastSync{};
			uint32_t frameIndex{ 0 };
			const char8_t* const modes[]{ u8"0", u8"1", u8"0", u8"1", u8"0", u8"1" };
			uint32_t modeIndex{ 0 };
			for (const char8_t* mode : modes)
			{
				// 後半の 2 回(async off / on)は SSAO を円形遮蔽物の手法で積む(LUT の初回コピーが async の区間に入る場合も通す)。
				(void)console.Execute(modeIndex >= 4 ? u8"r.SSAO.Method 1" : u8"r.SSAO.Method 0");
				++modeIndex;
				(void)console.Execute(mode[0] == u8'1' ? u8"r.SSAO.Async 1" : u8"r.SSAO.Async 0");
				(void)console.Execute(mode[0] == u8'1' ? u8"r.Bloom.Async 1" : u8"r.Bloom.Async 0");
				for (uint32_t f{ 0 }; f < 3; ++f)
				{
					system.GetDevice().BeginFrame();
					system.GetUploads().RetireCompleted();
					system.GetUploads().Flush();
					RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
					RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(kViewportId) };

					RenderView view{};
					view.SetDimensions(kWidth, kHeight);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetUnjitteredViewProj(view.GetViewProj());
					view.SetViewId(kViewportId);
					view.SetNearPlane(0.1f);
					RenderViewSettings viewSettings{};
					viewSettings.showGrid = false;
					view.SetSettings(viewSettings);
					view.SetFrameIndex(frameIndex);

					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, -2.0f };
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = frameIndex;
					const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);
					view.SetViewConstantsUnjittered(viewConstants.gpuAddress);

					const RGTextureHandle color{ pipeline.Render(graph, &scene, view, system.GetOrCreateViewState(kViewportId)) };
					EXPECT_TRUE(color.IsValid());

					struct KeepAlive final { RGTextureSRV color{}; };
					graph.AddComputePass<KeepAlive>(u8"AsyncKeepAlive",
						[&](ComputePassBuilder& builder, KeepAlive& data)
						{
							data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::SrvCompute);
							builder.SideEffect();
						},
						[](const RenderGraphRegistry&, const KeepAlive&, rhi::CommandContext&) {});
					graph.Compile();
					EXPECT_EQ(graph.ValidationErrorCount(), 0u) << "async=" << reinterpret_cast<const char*>(mode) << " frame " << f;
					lastSync = graph.Execute();
					system.GetDevice().EndFrame();
					++frameIndex;
				}
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();

			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr)
				{
					std::printf("[async] D3D12 warning: %s\n", text);
					continue;
				}
				ADD_FAILURE() << text;
			}
			(void)console.Execute(u8"r.DOF 1");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.SSAO.Method 0");
		}
	}
}
