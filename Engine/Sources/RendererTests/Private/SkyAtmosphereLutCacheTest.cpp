#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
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
#include <string>

// 大気のビュー非依存 LUT(透過率 / 多重散乱)がシーンの永続テクスチャとして共有され、大気の組成が変わったときだけ
// 積まれることを GPU グラフで確かめる(同じ計算をビューごと・フレームごとに重複させない)。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	TEST(SkyAtmosphereLutCache, ViewIndependentLutsAreSharedAcrossViewsAndFrames)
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
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"SkyAtmosphereLutCacheTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.AA 0");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.VolumetricFog 0");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.SSR 0");
			// SSS の出力(SceneColorSss)へ空を Load で描く経路は、inbox D3D12 のデバッグ層の既知の誤検出(ERROR 1422。
			// Agility 1.619.5 で解消)を踏み、以後の GPU テストがロック待ちで止まる。この検証に SSS は関係ないので切る。
			(void)console.Execute(u8"r.SSS 0");

			SkyAtmosphereParams params{};
			params.useDirectionalLightAsSun = false; // 太陽はパラメータで直接動かす(組成ではないので LUT は作り直さない)
			params.sunDirection[0] = 0.3f;
			params.sunDirection[1] = 0.6f;
			params.sunDirection[2] = 0.4f;
			scene.GetSkyAtmosphereFeature().SetParameters(params);

			constexpr uint32_t kWidth{ 96 };
			constexpr uint32_t kHeight{ 64 };
			constexpr uint32_t kRowPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
			constexpr uint32_t kFrameBytes{ kRowPitch * kHeight };
			constexpr uint32_t kFrames{ 6 };
			constexpr uint32_t kViews{ 2 };
			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
				.sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SkyLutReadback" }) };

			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationX(0.3f), Vector3f{ 0.0f, 2.0f, 0.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };

			// builds[frame][view] = そのグラフで(カリングされずに)積まれた静的 LUT のパス数。
			uint32_t builds[kFrames][kViews]{};
			rhi::SyncPoint lastSync{};
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				if (frame == 3)
				{
					params.sunDirection[0] = -0.5f; // 太陽だけ動かす = 作り直さない
					scene.GetSkyAtmosphereFeature().SetParameters(params);
				}
				if (frame == 4)
				{
					params.rayleighScattering[2] *= 1.5f; // 組成を変える = 1 回だけ作り直す
					scene.GetSkyAtmosphereFeature().SetParameters(params);
				}
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();
				for (uint32_t viewIndex = 0; viewIndex < kViews; ++viewIndex)
				{
					const uint32_t viewId{ viewIndex + 1 };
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
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, 0.0f };
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = frame;
					const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
					const RGTextureHandle color{ system.GetOrCreateViewportPipeline(viewId).Render(
						graph, &scene, view, system.GetOrCreateViewState(viewId)) };
					if (viewIndex == 0)
					{
						const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SkyLutReadback", readback,
							rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
								.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
							rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
						struct CopyData { RGTextureSRV color{}; };
						graph.AddComputePass<CopyData>(u8"SkyLutImageCopy",
							[&](ComputePassBuilder& builder, CopyData& data)
							{
								data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
								(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
							},
							[readback, frame, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
							{
								ctx.CopyTextureToBuffer(readback, frame * kFrameBytes, registry.GetTexture(color), 0, 0);
							});
					}
					graph.Compile();
					RenderGraphDebugSnapshot snapshot{};
					graph.BuildDebugSnapshot(snapshot);
					for (const auto& pass : snapshot.passes)
					{
						const std::string name{ AsChar(pass.name.c_str()) };
						if (!pass.culled && (name == "SkyTransmittanceLut" || name == "SkyMultiScatteringLut"))
						{
							++builds[frame][viewIndex];
						}
					}
					lastSync = graph.Execute(); // 実行後に「積んだ」が確定する(次のビューは読むだけ)
				}
				system.GetDevice().EndFrame();
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();

			// 最初のフレームの最初のビューだけが積む(2 本)。同じフレームの 2 つ目のビュー・以後のフレームは読むだけ。
			EXPECT_EQ(builds[0][0], 2u);
			EXPECT_EQ(builds[0][1], 0u);
			for (uint32_t frame = 1; frame < kFrames; ++frame)
			{
				const uint32_t expected{ frame == 4 ? 2u : 0u }; // 組成を変えたフレームの最初のビューだけ
				EXPECT_EQ(builds[frame][0], expected) << "frame " << frame;
				EXPECT_EQ(builds[frame][1], 0u) << "frame " << frame;
			}
			EXPECT_EQ(scene.GetSkyAtmosphereFeature().StaticLutBuildCount(), 2u);

			// 共有した LUT で描いた絵は、積んだフレームの絵と同じ(同じカメラ・同じ大気・同じ太陽)。
			const uint8_t* const base{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
			EXPECT_EQ(std::memcmp(base + 0 * kFrameBytes, base + 2 * kFrameBytes, kFrameBytes), 0)
				<< "キャッシュした LUT で描いた空が、LUT を積んだフレームと一致しない";
			// 組成を変えると空の色は変わる(古い LUT を使い続けていない)。
			EXPECT_NE(std::memcmp(base + 3 * kFrameBytes, base + 5 * kFrameBytes, kFrameBytes), 0)
				<< "大気の組成を変えても空が変わらない(古い LUT のまま)";

			(void)console.Execute(u8"r.SSS 1"); // 既定へ戻す(後続のテストへ持ち越さない)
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
