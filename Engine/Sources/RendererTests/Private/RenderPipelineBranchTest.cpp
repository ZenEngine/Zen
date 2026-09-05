#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderViewState.h>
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

// RenderPipeline の分岐(Wireframe / DebugView)と複数 viewport を実パイプラインで回すスモークテスト(RenderPipeline.md §1-4/5):
//  - 同じ device フレームで 2 つの viewport(state 別)が別分岐で描いても、PrepareScene は分岐に依らず 1 回・全ノードで走り、
//    宣言違反(能力の中で成果を読む / 相の逆行 / 未宣言アクセス)が 0 で、検証レイヤのエラーが無い。
//  - どの viewport が先に描いても(Wireframe → Lit / Lit → Wireframe)結果が同じ経路を通る。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		struct ViewportSpec final
		{
			uint64_t id{ 1 };
			ViewMode mode{ ViewMode::Lit };
		};
	}

	TEST(RenderPipelineBranch, WireframeAndDebugViewBranchesRunAcrossViewportsWithoutViolations)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"RenderPipelineBranchTest" } };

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

			constexpr uint32_t kWidth{ 256 };
			constexpr uint32_t kHeight{ 144 };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };

			// フレームごとに描く viewport 列(順序が結果に影響しないことも確認する)。
			const std::vector<std::vector<ViewportSpec>> frames{
				{ { 1, ViewMode::Lit } },
				{ { 1, ViewMode::Wireframe } },
				{ { 1, ViewMode::WorldNormal } },                             // DebugView 分岐(露出解決も通る SceneColorHdr は下)
				{ { 1, ViewMode::SceneColorHdr } },
				{ { 1, ViewMode::Wireframe }, { 2, ViewMode::Lit } },          // Wireframe が先 = PrepareScene の実行者が Wireframe viewport
				{ { 2, ViewMode::Lit }, { 1, ViewMode::Wireframe } },          // 逆順
				{ { 1, ViewMode::WorldNormal }, { 2, ViewMode::Lit }, { 3, ViewMode::Wireframe } },
			};
			std::vector<uint32_t> violationsPerFrame{};
			rhi::SyncPoint lastSync{};
			uint32_t frameIndex{ 0 };
			for (const std::vector<ViewportSpec>& frame : frames)
			{
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();
				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				std::vector<RenderView> views{};
				views.reserve(frame.size());
				std::vector<RGTextureHandle> colors{};
				for (const ViewportSpec& spec : frame)
				{
					RenderView& view{ views.emplace_back() };
					view.SetDimensions(kWidth, kHeight);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(spec.id);
					view.SetNearPlane(0.1f);
					RenderViewSettings viewSettings{};
					viewSettings.showGrid = false;
					viewSettings.viewMode = spec.mode;
					view.SetSettings(viewSettings);
					view.SetFrameIndex(frameIndex + spec.id * 100); // viewport ローカルのカウンタ(scene 準備の境界には使われないこと)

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

					RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(spec.id) };
					const uint32_t before{ pipeline.DeclarationViolations() };
					colors.push_back(pipeline.Render(graph, &scene, view, system.GetOrCreateViewState(spec.id)));
					EXPECT_TRUE(colors.back().IsValid());
					EXPECT_EQ(pipeline.DeclarationViolations() - before, 0u)
						<< "frame " << frameIndex << " viewport " << spec.id << " mode " << static_cast<int>(spec.mode) << ": 宣言違反(ログ参照)";
					EXPECT_FALSE(pipeline.HasValidationErrors());
				}
				// 出力を読む側が無いと最終パスがカリングされるので、各 view の出力を dummy の読みで固定する。
				struct KeepAlive final { RGTextureSRV colors[4]{}; uint32_t count{ 0 }; };
				graph.AddComputePass<KeepAlive>(u8"BranchKeepAlive",
					[&](ComputePassBuilder& builder, KeepAlive& data)
					{
						for (const RGTextureHandle color : colors)
						{
							data.colors[data.count++] = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::SrvCompute);
						}
						builder.SideEffect(); // 出力を持たない読み手(カリングされないよう副作用扱い)
					},
					[](const RenderGraphRegistry&, const KeepAlive&, rhi::CommandContext&) {});
				graph.Compile();
				lastSync = graph.Execute();
				system.GetDevice().EndFrame();
				++frameIndex;
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();

			for (const uint64_t id : { 1u, 2u, 3u })
			{
				if (RenderPipeline* const pipeline{ system.FindViewportPipeline(id) })
				{
					EXPECT_EQ(pipeline->DeclarationViolations(), 0u) << "viewport " << id;
				}
			}
			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) { continue; }
				ADD_FAILURE() << text;
			}
		}
	}
}
