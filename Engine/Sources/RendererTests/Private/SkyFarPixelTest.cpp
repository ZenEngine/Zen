#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include "TestCVars.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// 空の画素(深度 0 = 無限遠)の描き方が「速い空(SkyView LUT)」の有無で変わらないこと。
// 速い空を切ると空の画素は通常のレイマーチへ進む。その前に「速い大気遠近(3D LUT)」の分岐が深度 0 を逆射影して
// w = 0 の割り算(Inf/NaN)になり、全天が描かれなかった(SkyRayMarching.slang)。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	TEST(SkyAtmospherePipeline, FarPixelsMatchWithAndWithoutFastSky)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{}; // 抜けるときに元へ戻す(後続テストの描画経路を変えない)
			(void)cvars.Set(u8"r.AA", u8"0");
			(void)cvars.Set(u8"r.VolumetricClouds", u8"0");
			(void)cvars.Set(u8"r.VolumetricFog", u8"0");
			(void)cvars.Set(u8"r.AutoExposure", u8"0");
			(void)cvars.Set(u8"r.SSR", u8"0");
			(void)cvars.Set(u8"r.SSS", u8"0");

			constexpr uint32_t kWidth{ 64 };
			constexpr uint32_t kHeight{ 64 };
			constexpr uint32_t kRowPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
			constexpr uint32_t kBytes{ kRowPitch * kHeight };
			// 地上 2m から少し上を向く = 全画素が空(ジオメトリ無し)。
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationX(-0.4f), Vector3f{ 0.0f, 2.0f, 0.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };

			const auto render = [&](const bool fastSky, const uint32_t viewId)
			{
				SkyAtmosphereParams params{};
				params.useDirectionalLightAsSun = false;
				// 単位ベクトルで渡す(速い空の LUT は天頂成分から方向を作り直し、レイマーチはそのまま位相関数に使う)。
				const Vector3f sun{ Vector3f{ 0.3f, 0.6f, 0.4f }.NormalizedUnsafe() };
				params.sunDirection[0] = sun.GetX();
				params.sunDirection[1] = sun.GetY();
				params.sunDirection[2] = sun.GetZ();
				params.fastSky = fastSky;
				params.fastAerialPerspective = true; // 既定(速い大気遠近は有効のまま)
				scene.GetSkyAtmosphereFeature().SetParameters(params);

				const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({ .sizeInBytes = kBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SkyFarReadback" }) };
				constexpr uint32_t kFrames{ 3 };
				for (uint32_t frame = 0; frame < kFrames; ++frame)
				{
					system.GetDevice().BeginFrame();
					system.GetUploads().RetireCompleted();
					system.GetUploads().Flush();
					RenderView view{};
					view.SetDimensions(kWidth, kHeight);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(viewId);
					view.SetNearPlane(0.1f);
					RenderViewSettings viewSettings{};
					viewSettings.showGrid = false;
					view.SetSettings(viewSettings);
					view.SetFrameIndex(frame);
					PerViewConstants perView{};
					perView.viewProj = view.ViewProj();
					perView.invViewProj = view.ViewProj().InverseFast();
					perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, 0.0f };
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = frame;
					const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ system.GetDevice(), pool };
					const RGTextureHandle color{ system.GetOrCreateViewportPipeline(viewId).Render(
						graph, &scene, view, system.GetOrCreateViewState(viewId)) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SkyFarReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData { RGTextureSRV color{}; };
					graph.AddComputePass<CopyData>(u8"SkyFarCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
						});
					graph.Compile();
					system.GetDevice().WaitCpu(graph.Execute());
					system.GetDevice().EndFrame();
				}
				std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kHeight * 4);
				const auto* mapped{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < kHeight; ++y)
				{
					std::memcpy(pixels.data() + static_cast<size_t>(y) * kWidth * 4, mapped + y * kRowPitch, kWidth * 4);
				}
				system.GetDevice().DestroyBuffer(readback);
				system.GetDevice().WaitIdle();
				return pixels;
			};

			const std::vector<uint8_t> fast{ render(true, 1) };
			const std::vector<uint8_t> marched{ render(false, 2) };
			// LUT とレイマーチは近似の差がある = 平均の差だけを見る(壊れていれば空が黒か 1 色になり数十階調ずれる)。
			double sumDiff{ 0.0 };
			double sumFast{ 0.0 };
			double sumMarched{ 0.0 };
			for (size_t i = 0; i < fast.size(); ++i)
			{
				if (i % 4 == 3) { continue; }
				sumDiff += fast[i] > marched[i] ? fast[i] - marched[i] : marched[i] - fast[i];
				sumFast += fast[i];
				sumMarched += marched[i];
			}
			const double channels{ static_cast<double>(fast.size()) * 3.0 / 4.0 };
			const double meanDiff{ sumDiff / channels };
			std::printf("[skyfar] 平均: 速い空 %.1f / レイマーチ %.1f / 平均差 %.2f 階調\n",
				sumFast / channels, sumMarched / channels, meanDiff);
			EXPECT_GT(sumFast / channels, 20.0) << "前提: 速い空が明るい空を描いている";
			EXPECT_LT(meanDiff, 6.0) << "速い空を切ると空の画素が壊れる(速い大気遠近の分岐が深度 0 を逆射影している?)";

			system.GetDevice().WaitIdle();
		}
	}
}
