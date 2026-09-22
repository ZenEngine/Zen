#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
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
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

// 解像度の契約(RenderFrameContextCleanup.md): SceneColor/SceneDepth は内部解像度、OutputColor(Upscale の成果)が出力解像度。
//  - 内部 != 出力(アップスケーラ無し = バイリニアのフォールバック)でも、内部 == 出力でも、最終画像は常に出力解像度で宣言違反 0。
//  - DebugView 分岐(Upscale が無い)でも Exposure 成果を読む DebugView ノードが成立する。
//  - 契約の穴(Upscale を外しても compile が通る)は RenderPipelineNodeTest の DisablingEachStandardNodeMatchesTheContractTable が塞ぐ。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		struct FrameCase final
		{
			uint32_t renderWidth;
			uint32_t renderHeight;
			uint32_t outputWidth;
			uint32_t outputHeight;
			ViewMode viewMode;
			uint32_t expectedWidth;  // 最終画像に期待する寸法(Main = 出力解像度 / DebugView = 内部解像度で置き換え)
			uint32_t expectedHeight;
		};
	}

	TEST(RenderPipelineOutputResolution, FinalImageIsOutputResolutionWithAndWithoutUpscaleAndInDebugView)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"RenderPipelineOutputResolutionTest" } };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.XeSS 0");            // アップスケーラ無し = Upscale のバイリニア経路
		(void)console.Execute(u8"r.VolumetricClouds 0");
		(void)console.Execute(u8"r.AutoExposure 1");     // Exposure が自動露出パスを積む経路も通す
		(void)console.Execute(u8"r.SSR 0");
		(void)console.Execute(u8"r.AA 2");               // FXAA(独立ノード)を Main で走らせる

		GpuDirectionalLight sun{};
		sun.intensity = 4.0f;
		sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
		sun.direction[0] = 0.3f;
		sun.direction[1] = -0.8f;
		sun.direction[2] = 0.5f;
		(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

		constexpr uint64_t kViewportId{ 11 };
		const FrameCase cases[]{
			{ 128, 72, 256, 144, ViewMode::Lit, 256, 144 },   // 内部 != 出力: バイリニア + 深度ポイントリサンプル
			{ 256, 144, 256, 144, ViewMode::Lit, 256, 144 },  // 内部 == 出力: OutputColor はハンドル素通し(でも必ず生成)
			{ 256, 144, 256, 144, ViewMode::Depth, 256, 144 }, // DebugView 分岐(等倍。結線層は置き換え表示を等倍にする)
			{ 128, 72, 256, 144, ViewMode::Lit, 256, 144 },   // 戻して再度(履歴/状態が解像度変更を跨いでも壊れない)
		};

		std::atomic<uint32_t> sizeMismatches{ 0 };
		rhi::SyncPoint lastSync{};
		uint32_t frameIndex{ 0 };
		for (const FrameCase& frameCase : cases)
		{
			system.GetDevice().BeginFrame();
			system.GetUploads().RetireCompleted();
			system.GetUploads().Flush();
			RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
			RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(kViewportId) };
			EXPECT_FALSE(pipeline.HasValidationErrors());

			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(frameCase.outputWidth) / static_cast<float>(frameCase.outputHeight), 0.1f) };

			RenderView view{};
			view.SetDimensions(frameCase.renderWidth, frameCase.renderHeight);
			view.SetOutputDimensions(frameCase.outputWidth, frameCase.outputHeight);
			view.SetViewTransforms(worldToView, viewToClip);
			view.SetUnjitteredViewProj(view.ViewProj());
			view.SetViewId(kViewportId);
			view.SetNearPlane(0.1f);
			RenderViewSettings viewSettings{};
			viewSettings.showGrid = false;
			viewSettings.viewMode = frameCase.viewMode;
			view.SetSettings(viewSettings);
			view.SetFrameIndex(frameIndex);

			PerViewConstants perView{};
			perView.viewProj = view.ViewProj();
			perView.invViewProj = view.ViewProj().InverseFast();
			perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, -2.0f };
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			perView.frameIndex = frameIndex;
			const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
			view.SetViewConstants(viewConstants.gpuAddress);
			view.SetViewConstantsUnjittered(viewConstants.gpuAddress);

			const uint32_t violationsBefore{ pipeline.DeclarationViolations() };
			const RGTextureHandle color{ pipeline.Render(graph, &scene, view, system.GetOrCreateViewState(kViewportId)) };
			EXPECT_TRUE(color.IsValid()) << "frame " << frameIndex;
			EXPECT_EQ(pipeline.DeclarationViolations() - violationsBefore, 0u) << "frame " << frameIndex << ": 宣言違反(ログ参照)";
			EXPECT_FALSE(pipeline.HasValidationErrors());
			EXPECT_EQ(RenderPipeline::SelectBranch(frameCase.viewMode),
				frameCase.viewMode == ViewMode::Lit ? RenderBranch::Main : RenderBranch::DebugView);

			// 最終画像の実寸を実行時に検証する(desc は Compile 後にしか確定しない)。
			struct KeepAlive final { RGTextureSRV color{}; RGTextureHandle handle{}; };
			const uint32_t expectedWidth{ frameCase.expectedWidth };
			const uint32_t expectedHeight{ frameCase.expectedHeight };
			graph.AddComputePass<KeepAlive>(u8"OutputResolutionCheck",
				[&](ComputePassBuilder& builder, KeepAlive& data)
				{
					data.handle = color;
					data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::SrvCompute);
					builder.SideEffect();
				},
				[&sizeMismatches, expectedWidth, expectedHeight](const RenderGraphRegistry& registry, const KeepAlive& data, rhi::CommandContext&)
				{
					const rhi::TextureDesc& desc{ registry.GetTextureDesc(data.handle) };
					if (desc.width != expectedWidth || desc.height != expectedHeight)
					{
						++sizeMismatches;
					}
				});
			graph.Compile();
			lastSync = graph.Execute();
			system.GetDevice().EndFrame();
			++frameIndex;
		}
		system.GetDevice().WaitCpu(lastSync);
		system.GetDevice().WaitIdle();
		EXPECT_EQ(sizeMismatches.load(), 0u) << "最終画像の寸法が期待(Main = 出力解像度 / DebugView = 等倍)と違う";
		(void)console.Execute(u8"r.AA 1");
		(void)console.Execute(u8"r.AutoExposure 0");
	}
}
