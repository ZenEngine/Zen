#include <ZnXessUpscaler/XessUpscaler.h>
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
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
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
#include <cmath>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

// XeSS プラグイン(XessUpscaler モジュール)のスモーク:
//  - SDK の配布/リンク/DLL コピー(ZenDeps.json "XeSS" + XeSS.sharpmake.cs)= バージョン問い合わせが通る。
//  - 登録 → r.XeSS 1 で標準 Recipe が「Taa 無し + XeSS.Upscaler(Output の前)」になり、ジッタ能力の provider が XeSS ノードになる。
//  - 実パイプライン(内部 1/2 解像度)で xessD3D12Execute を積み、最終画像が出力解像度・宣言違反 0・検証レイヤ 0。
//  - r.XeSS 0 で既存パイプラインが次の取得時に標準構成へ戻る(登録簿世代 → GetOrCreateViewportPipeline が作り直す)。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		[[nodiscard]] int32_t AaModeCVar()
		{
			ICVar* const cvar{ ConsoleRegistry::Get().FindCVar(u8"r.AA") };
			return cvar != nullptr && cvar->GetType() == CVarType::Int ? static_cast<CVarInt*>(cvar)->Get() : -1;
		}

		struct ScopedXessRegistration final
		{
			ScopedXessRegistration() { (void)RegisterXessUpscaler(); }
			~ScopedXessRegistration()
			{
				(void)ConsoleRegistry::Get().Execute(u8"r.XeSS 0");
				UnregisterXessUpscaler();
			}
		};
	}

	TEST(XessUpscaler, SdkVersionQuery)
	{
		// libxess.dll が実行ファイルの隣に無ければプロセス起動自体が失敗するので、ここまで来れば DLL は届いている。
		XessSdkVersion version{};
		const bool available{ IsXessSdkAvailable() };
		const bool queried{ QueryXessSdkVersion(version) };
		EXPECT_EQ(available, queried);
		if (available)
		{
			// xessGetVersion が返すのは SDK 番号ではなく超解像ライブラリ(libxess)の番号(SDK 3.0.2 同梱 = 2.0.2)。メジャーだけを見る。
			EXPECT_GE(version.major, 2u);
		}
	}

	TEST(XessUpscaler, RecipeCustomizerSwapsTaaForXessNode)
	{
		ScopedXessRegistration registration{};
		ConsoleRegistry& console{ ConsoleRegistry::Get() };

		(void)console.Execute(u8"r.XeSS 0");
		const RenderPipelineRecipe off{ DefaultRenderPipelineRecipe() };
		EXPECT_TRUE(off.Contains(StringId{ u8"Taa" }));
		EXPECT_FALSE(off.Contains(StringId{ kXessUpscalerNodeId }));

		const uint64_t before{ RenderPipelineNodeRegistry::Get().Generation() };
		(void)console.Execute(u8"r.XeSS 1");
		EXPECT_NE(RenderPipelineNodeRegistry::Get().Generation(), before) << "r.XeSS の切替で登録簿世代が進む(パイプラインが作り直される)";
		const RenderPipelineRecipe on{ DefaultRenderPipelineRecipe() };
		EXPECT_FALSE(on.Contains(StringId{ u8"Taa" }));
		EXPECT_TRUE(on.Contains(StringId{ kXessUpscalerNodeId }));
		// XeSS.Upscaler は Upscale(フォールバックのリサンプル)の直前に入る。
		const std::vector<RenderPipelineNodeRequest>& nodes{ on.Nodes() };
		size_t xessIndex{ nodes.size() };
		size_t outputIndex{ nodes.size() };
		for (size_t i{ 0 }; i < nodes.size(); ++i)
		{
			if (nodes[i].instanceId == StringId{ kXessUpscalerNodeId }) { xessIndex = i; }
			if (nodes[i].instanceId == StringId{ u8"Upscale" }) { outputIndex = i; }
		}
		ASSERT_LT(xessIndex, nodes.size());
		ASSERT_LT(outputIndex, nodes.size());
		EXPECT_EQ(xessIndex + 1, outputIndex);
		// r.XeSS 1 は r.AA 3(External)を含意する。
		EXPECT_EQ(AaModeCVar(), 3) << "r.AA = 3(External)";
	}

	TEST(XessUpscaler, PipelineUpscalesToOutputResolutionWithoutViolations)
	{
		if (!IsXessSdkAvailable())
		{
			GTEST_SKIP() << "XeSS SDK 無しのビルド。";
		}
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			ScopedXessRegistration registration{};
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"XessUpscalerPipelineTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.VisBuffer 1");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.SSR 0");
			(void)console.Execute(u8"r.XeSS.Quality -1"); // 内部解像度はこのテストの renderScale に従う
			(void)console.Execute(u8"r.XeSS 1");          // r.AA 3 を含意

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

			constexpr uint32_t kWidth{ 256 };
			constexpr uint32_t kHeight{ 144 };
			constexpr float kRenderScale{ 0.5f };
			constexpr uint64_t kViewportId{ 7 };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };

			std::atomic<uint32_t> outputSizeMismatches{ 0 };
			rhi::SyncPoint lastSync{};
			bool executedAny{ false };
			bool initFailed{ false };
			for (uint32_t frameIndex{ 0 }; frameIndex < 4; ++frameIndex)
			{
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();
				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };

				RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(kViewportId) };
				EXPECT_TRUE(pipeline.Recipe().Contains(StringId{ kXessUpscalerNodeId })) << "r.XeSS 1 の標準 Recipe に XeSS ノードが入る";
				EXPECT_FALSE(pipeline.Recipe().Contains(StringId{ u8"Taa" }));
				EXPECT_NE(pipeline.Capability<ITemporalJitterProvider>(), nullptr) << "ジッタ能力の provider は XeSS ノード";

				// ジッタ/内部解像度は provider が決める(結線層と同じ手順)。
				ITemporalJitterProvider::Request request{};
				request.frameIndex = frameIndex;
				request.outputWidth = kWidth;
				request.outputHeight = kHeight;
				request.requestedRenderScale = kRenderScale;
				// view 設定全体を渡す(ViewMode に加えて ShowFlags::AntiAliasing も見られる)。
				const RenderViewSettings temporalSettings{};
				const ITemporalJitterProvider::Result temporal{
					pipeline.ResolveTemporalViewSetup(temporalSettings, request) };
				EXPECT_TRUE(temporal.active);
				EXPECT_FLOAT_EQ(temporal.renderScale, kRenderScale);
				EXPECT_LE(std::abs(temporal.pixelX), 0.5f);
				EXPECT_LE(std::abs(temporal.pixelY), 0.5f);

				const uint32_t renderWidth{ static_cast<uint32_t>(kWidth * temporal.renderScale) };
				const uint32_t renderHeight{ static_cast<uint32_t>(kHeight * temporal.renderScale) };
				RenderView view{};
				view.SetDimensions(renderWidth, renderHeight);
				view.SetOutputDimensions(kWidth, kHeight);
				view.SetViewTransforms(worldToView, viewToClip);
				view.SetUnjitteredViewProj(view.ViewProj());
				view.SetJitter(temporal.pixelX * 2.0f / static_cast<float>(renderWidth), temporal.pixelY * 2.0f / static_cast<float>(renderHeight));
				view.SetViewId(kViewportId);
				view.SetNearPlane(0.1f);
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				viewSettings.viewMode = ViewMode::Lit;
				view.SetSettings(viewSettings);
				view.SetFrameIndex(frameIndex);
				// 履歴世代: frame 2 でカメラカット相当(InvalidateTemporalHistory)を模す → XeSS も履歴をリセットすること。
				const uint32_t epoch{ frameIndex >= 2 ? 2u : 1u };
				view.SetTemporalEpoch(epoch);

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

				const uint32_t before{ pipeline.DeclarationViolations() };
				const RGTextureHandle color{ pipeline.Render(graph, &scene, view, system.GetOrCreateViewState(kViewportId)) };
				EXPECT_TRUE(color.IsValid());
				EXPECT_EQ(pipeline.DeclarationViolations() - before, 0u) << "frame " << frameIndex << ": 宣言違反(ログ参照)";
				EXPECT_FALSE(pipeline.HasValidationErrors());
				if (DidXessUpscaleLastRender(pipeline))
				{
					executedAny = true;
					// 初回(frame 0)と世代変化(frame 2)でだけリセット。連続フレーム(1, 3)は履歴を引き継ぐ。
					EXPECT_EQ(DidXessResetHistoryLastRender(pipeline), frameIndex == 0 || frameIndex == 2)
						<< "frame " << frameIndex << ": 履歴世代(TemporalEpoch)の変化で XeSS の履歴がリセットされるべき";
				}
				else if (frameIndex == 0)
				{
					initFailed = true; // SDK が初期化できない環境(非対応 GPU/ドライバ)。以降の期待は緩める
				}

				struct KeepAlive final { RGTextureSRV color{}; RGTextureHandle handle{}; };
				graph.AddComputePass<KeepAlive>(u8"XessKeepAlive",
					[&](ComputePassBuilder& builder, KeepAlive& data)
					{
						data.handle = color;
						data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::SrvCompute);
						builder.SideEffect();
					},
					[&outputSizeMismatches](const RenderGraphRegistry& registry, const KeepAlive& data, rhi::CommandContext&)
					{
						const rhi::TextureDesc& desc{ registry.GetTextureDesc(data.handle) };
						if (desc.width != kWidth || desc.height != kHeight)
						{
							++outputSizeMismatches;
						}
					});
				graph.Compile();
				lastSync = graph.Execute();
				system.GetDevice().EndFrame();
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();
			EXPECT_EQ(outputSizeMismatches.load(), 0u) << "最終画像は常に出力解像度";
			if (initFailed && !executedAny)
			{
				std::printf("[xess] SDK を初期化できない環境(非対応 GPU/ドライバ)。Output のバイリニアへフォールバックしたことだけを確認\n");
			}
			else
			{
				EXPECT_TRUE(executedAny) << "xessD3D12Execute が積まれる";
			}

			// r.XeSS 0 → 登録簿世代が進み、次の取得で標準構成(Taa あり・XeSS 無し)へ作り直される。
			(void)console.Execute(u8"r.XeSS 0");
			RenderPipeline& rebuilt{ system.GetOrCreateViewportPipeline(kViewportId) };
			EXPECT_FALSE(rebuilt.Recipe().Contains(StringId{ kXessUpscalerNodeId }));
			EXPECT_TRUE(rebuilt.Recipe().Contains(StringId{ u8"Taa" }));
			EXPECT_EQ(AaModeCVar(), 1) << "r.XeSS 0 で r.AA は 1(TAA)へ戻る";

			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr)
				{
					std::printf("[xess] D3D12 warning: %s\n", text);
					continue;
				}
				ADD_FAILURE() << text;
			}
		}
	}
}
