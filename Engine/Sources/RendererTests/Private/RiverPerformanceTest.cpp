#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

// 川の水面の GPU 時間(Docs/Design/River.md §9)。フルパイプラインで Water パス(帯のラスタ + FBM 波 + 泡 + 水の共有シェーディング)
// を測る。opt-in:
//   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=RiverPerformance.*
// 取り決めは OceanPerformance と同じ: 検証レイヤ無効・ウォームアップを捨てる・構成は交互に測る・中央値と最小値。合否判定は置かない。
namespace zen::test
{
	namespace
	{
		using RiverPerfViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		constexpr uint32_t kRiverPerfWidth{ 1920 };
		constexpr uint32_t kRiverPerfHeight{ 1080 };
		constexpr uint32_t kRiverPerfWarmupFrames{ 24 };
		constexpr uint32_t kRiverPerfMeasureFrames{ 32 };
		constexpr uint32_t kRiverPerfRepetitions{ 5 };

		[[nodiscard]] double RiverPerfPercentile(std::vector<double> values, const double fraction)
		{
			if (values.empty()) { return 0.0; }
			std::sort(values.begin(), values.end());
			const size_t index{ static_cast<size_t>(fraction * static_cast<double>(values.size() - 1) + 0.5) };
			return values[(std::min)(index, values.size() - 1)];
		}
	}

	TEST(RiverPerformance, DISABLED_SteadyStateWaterCost)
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
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"RiverPerfTest" } };
		RenderGraphProfiler profiler{ system.GetDevice() };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.VisBuffer 1");
		(void)console.Execute(u8"r.AA 0");
		(void)console.Execute(u8"r.AutoExposure 0");
		(void)console.Execute(u8"r.SSR 0");
		(void)console.Execute(u8"r.VolumetricFog 0");
		(void)console.Execute(u8"r.VolumetricClouds 0");
		(void)console.Execute(u8"r.Ocean 0");
		scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

		GpuDirectionalLight sun{};
		sun.intensity = 4.0f;
		const Vector3f sunDirection{ Vector3f{ 0.3f, -0.5f, 0.8f }.NormalizedUnsafe() };
		sun.direction[0] = sunDirection.GetX();
		sun.direction[1] = sunDirection.GetY();
		sun.direction[2] = sunDirection.GetZ();
		sun.angularRadius = 0.00465f;
		(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

		// 幅 24 m・長さ 400 m の直線の川(+Z へ流れる。水面 y = 0)。頂点間隔 = 縦 1 m / 横 1.5 m(既定の刻みと 16 分割)。
		// 焼いた流れ・泡テクスチャ込み(TaskSystem を渡さない = Acquire で同期に焼く)。
		std::vector<RiverRibbonSample> samples{};
		for (uint32_t i = 0; i <= 400; ++i)
		{
			RiverRibbonSample s{};
			s.position = Vector3f{ 0.0f, 0.0f, -50.0f + static_cast<float>(i) };
			s.flowDir = Vector3f{ 0.0f, 0.0f, 1.0f };
			s.halfWidth = 12.0f;
			s.distance = static_cast<float>(i);
			samples.push_back(s);
		}
		RiverFeature& river{ scene.GetRiverFeature() };
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() },
			RiverFeature::FlowBakeSettings(), 1.2f) };
		RiverSettings settings{};
		settings.flowSpeed = 1.5f; // 中心で急流の閾値付近 = FBM が穏やか ↔ 急流の両方を通る
		const RiverHandle handle{ river.Acquire(settings, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, 1u,
			std::move(domain)) };
		ASSERT_NE(river.GetInstance(handle), nullptr);

		const Vector3f cameraWs{ 0.0f, 4.0f, 0.0f };
		float perfPitchRadians{ 0.0f };
		uint64_t frameIndex{ 0 };
		rhi::SyncPoint lastSync{};
		std::map<std::string, double>* perPassSink{ nullptr };
		const auto runFrame{ [&](double& waterMs, double& frameMs) {
			const uint64_t frame{ frameIndex++ };
			system.GetDevice().BeginFrame();
			profiler.BeginFrame();
			system.GetUploads().RetireCompleted();
			system.GetUploads().Flush();

			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromRotationY(3.14159265f) * Quaternion::FromRotationX(perfPitchRadians), cameraWs) };
			RenderView view{};
			view.SetDimensions(kRiverPerfWidth, kRiverPerfHeight);
			view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kRiverPerfWidth) / static_cast<float>(kRiverPerfHeight), 0.1f));
			view.SetViewId(1);
			view.SetNearPlane(0.1f);
			view.SetTimeSeconds(static_cast<double>(frame) / 60.0);
			RenderViewSettings viewSettings{};
			viewSettings.showGrid = false;
			view.SetSettings(viewSettings);
			view.SetFrameIndex(frame);

			RiverPerfViewConstants perView{};
			perView.viewProj = view.ViewProj();
			perView.invViewProj = view.ViewProj().InverseFast();
			perView.cameraWorldPos = cameraWs;
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			perView.frameIndex = static_cast<uint32_t>(frame);
			const rhi::TransientAllocation viewConstants{
				system.GetDevice().AllocateTransient(sizeof(RiverPerfViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(RiverPerfViewConstants));
			view.SetViewConstants(viewConstants.gpuAddress);

			RenderGraph graph{ system.GetDevice(), pool, &profiler, &taskSystem };
			const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view,
				system.GetOrCreateViewState(1)) };
			// 最終色の読み手(無いと Water・後処理が cull されて計測から消える = OceanPerformance と同じ)。
			struct RiverPerfSinkData final
			{
				RGTextureSRV color{};
			};
			(void)graph.AddComputePass<RiverPerfSinkData>(u8"RiverPerfOutputSink",
				[&](ComputePassBuilder& builder, RiverPerfSinkData& data)
				{
					data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::SrvCompute);
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const RiverPerfSinkData&, rhi::CommandContext&) {});
			graph.Compile();
			lastSync = graph.Execute();
			system.GetDevice().EndFrame();
			waterMs = 0.0;
			frameMs = 0.0;
			for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
			{
				const std::string name{ AsChar(timing.passName.c_str()) };
				if (perPassSink != nullptr) { (*perPassSink)[name] += timing.milliseconds; }
				frameMs += timing.milliseconds;
				if (name == "Water") { waterMs += timing.milliseconds; }
			}
		} };

		// 水面の内訳は「基準 − 要素を止めた構成」で読む(r.River.ProfileDisable: 1 FBM / 2 泡テクスチャ / 4 頂点変位 / 8 焼いた流れ)。
		struct RiverPerfScenario final
		{
			const char* label;
			const char8_t* command;
			float pitchRadians;
		};
		constexpr float kDown{ -1.0f };
		const RiverPerfScenario scenarios[]{
			{ "horizon baseline", nullptr, -0.12f },
			{ "down baseline", nullptr, kDown },
			{ "down FBM off", u8"r.River.ProfileDisable 1", kDown },
			{ "down foam texture off", u8"r.River.ProfileDisable 2", kDown },
			{ "down displacement off", u8"r.River.ProfileDisable 4", kDown },
			{ "down flow texture off", u8"r.River.ProfileDisable 8", kDown },
			{ "down all river off", u8"r.River.ProfileDisable 15", kDown },
			{ "down river hidden", u8"r.River 0", kDown },
		};
		struct RiverPerfSamples final
		{
			std::vector<double> water, frame;
			std::map<std::string, double> lastPerPass{};
		};
		std::vector<RiverPerfSamples> results(std::size(scenarios));
		for (uint32_t repetition = 0; repetition < kRiverPerfRepetitions; ++repetition)
		{
			for (size_t i = 0; i < std::size(scenarios); ++i)
			{
				perfPitchRadians = scenarios[i].pitchRadians;
				(void)console.Execute(u8"r.River 1");
				(void)console.Execute(u8"r.River.ProfileDisable 0");
				if (scenarios[i].command != nullptr)
				{
					(void)console.Execute(scenarios[i].command);
				}
				double waterMs{}, frameMs{};
				for (uint32_t frame = 0; frame < kRiverPerfWarmupFrames; ++frame) { runFrame(waterMs, frameMs); }
				const bool lastRepetition{ repetition + 1 == kRiverPerfRepetitions };
				if (lastRepetition)
				{
					results[i].lastPerPass.clear();
					perPassSink = &results[i].lastPerPass;
				}
				double waterSum{ 0.0 }, frameSum{ 0.0 };
				for (uint32_t frame = 0; frame < kRiverPerfMeasureFrames; ++frame)
				{
					runFrame(waterMs, frameMs);
					waterSum += waterMs;
					frameSum += frameMs;
				}
				perPassSink = nullptr;
				system.GetDevice().WaitCpu(lastSync);
				system.GetDevice().WaitIdle();
				results[i].water.push_back(waterSum / kRiverPerfMeasureFrames);
				results[i].frame.push_back(frameSum / kRiverPerfMeasureFrames);
			}
		}
		(void)console.Execute(u8"r.River 1");
		(void)console.Execute(u8"r.River.ProfileDisable 0");
		(void)console.Execute(u8"r.Ocean 1");

		std::printf("[river perf] %ux%u, repetitions %u (median / min ms)\n", kRiverPerfWidth, kRiverPerfHeight, kRiverPerfRepetitions);
		for (size_t i = 0; i < std::size(scenarios); ++i)
		{
			const RiverPerfSamples& r{ results[i] };
			std::printf("[river perf] %-24s water %6.3f/%6.3f  frame %6.3f/%6.3f\n", scenarios[i].label,
				RiverPerfPercentile(r.water, 0.5), RiverPerfPercentile(r.water, 0.0),
				RiverPerfPercentile(r.frame, 0.5), RiverPerfPercentile(r.frame, 0.0));
			if (i == 1)
			{
				for (const auto& [name, totalMs] : r.lastPerPass)
				{
					const double ms{ totalMs / kRiverPerfMeasureFrames };
					if (ms >= 0.05) { std::printf("[river perf]     %-28s %6.3f ms\n", name.c_str(), ms); }
				}
			}
		}
		river.Release(handle);
		system.GetDevice().WaitIdle();
	}
}
