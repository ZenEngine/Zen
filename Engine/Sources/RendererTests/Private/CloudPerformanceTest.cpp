#include "TestBenchDevice.h" // 計測用のデバイス(検証なし)
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/VolumetricCloudsFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// 雲の **性能計測** モード(CloudPipelineTest とは別。あちらは検証レイヤ Full の正しさ検証で、
// その時間を性能値として読んではいけない)。ここでの取り決め:
//   - 検証レイヤ無効・ウォームアップ後のみ集計・平均と上位パーセンタイルを併記。
//   - 固定するもの: カメラ / 太陽 / 天候 / 風 / 露出 / 時刻。frameIndex だけを進める
//     (時間再構成のサブピクセル位相は進めるが、雲の形は動かさない)。
//   - 集計区間は時間再構成の 1 周期(resolutionDivisor²)の整数倍に合わせる。
//   - 設定変更後は 40 フレームの推移をそのまま出す(完成グリッドを捨てた直後の窓を見るため)。
// 合否判定は置かない(ハードウェア依存)。数値を出す土台で、予算の決定は出力を見て行う。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		constexpr uint32_t kWidth{ 1280 };
		constexpr uint32_t kHeight{ 720 };
		constexpr uint32_t kSubPixelCycle{ 16 };  // r.VolumetricClouds.ResolutionDivisor 4 = 4x4
		// 太陽方向を変えると太陽グリッドの周回がやり直しになる(既定 2 スライス/フレームで 16 フレーム)。
		// 完成後の定常だけを測るため、ウォームアップは 1 周回ぶん + 余裕を取る。
		constexpr uint32_t kWarmupFrames{ 24 };
		constexpr uint32_t kMeasureFrames{ kSubPixelCycle };
		// **構成は交互に測る**。同じバイナリ・同じシーンでも実行ごとに 2 割以上ぶれる(他プロセスの GPU 競合・
		// クロック変動)ので、構成ごとに続けて測ると差がドリフトに飲まれる。構成を回しながら繰り返し、
		// 構成ごとの中央値と最小値で比べる(最小値 = 競合の少ない回 = 真のコストに一番近い)。
		constexpr uint32_t kRepetitions{ 5 };

		/** 1 フレームぶんの雲パス時間(ms)。パス名は RenderGraph のパス名と一致。 */
		struct CloudFrameCost final
		{
			double rayMarchMs{ 0.0 };
			double sunGridMs{ 0.0 };
			double shadowMs{ 0.0 };
			[[nodiscard]] double TotalMs() const noexcept { return rayMarchMs + sunGridMs + shadowMs; }
		};

		[[nodiscard]] CloudFrameCost CollectCloudCost(const RenderGraphProfiler& profiler)
		{
			CloudFrameCost cost{};
			for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
			{
				const std::string name{ AsChar(timing.passName.c_str()) };
				if (name == "CloudRayMarching") { cost.rayMarchMs += timing.milliseconds; }
				else if (name == "CloudSunDensityGrid") { cost.sunGridMs += timing.milliseconds; }
				else if (name == "CloudShadowMap") { cost.shadowMs += timing.milliseconds; }
			}
			return cost;
		}

		[[nodiscard]] double Mean(std::vector<double> values)
		{
			if (values.empty()) { return 0.0; }
			double sum{ 0.0 };
			for (const double v : values) { sum += v; }
			return sum / static_cast<double>(values.size());
		}

		/** 上位パーセンタイル(最近傍順位法)。平均だけだと変更直後のスパイクが埋もれる。 */
		[[nodiscard]] double Percentile(std::vector<double> values, const double fraction)
		{
			if (values.empty()) { return 0.0; }
			std::sort(values.begin(), values.end());
			const size_t index{ static_cast<size_t>(fraction * static_cast<double>(values.size() - 1) + 0.5) };
			return values[(std::min)(index, values.size() - 1)];
		}

		/** 計測シナリオを回すための最小ハーネス(パイプライン 1 本 + プロファイラ)。 */
		class CloudCostHarness final
		{
		public:
			CloudCostHarness(RenderSystem& system, RenderScene& scene, RenderGraphResourcePool& pool,
				TaskSystem& taskSystem, RenderGraphProfiler& profiler)
				: _system{ system }, _scene{ scene }, _pool{ pool }, _tasks{ taskSystem }, _profiler{ profiler }
			{
			}

			/** 太陽の向き(進行方向。単位ベクトルで渡す)。 */
			void SetSun(const Vector3f& direction, const float intensity)
			{
				GpuDirectionalLight sun{};
				sun.intensity = intensity;
				sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
				const Vector3f d{ direction.NormalizedUnsafe() };
				sun.direction[0] = d.GetX();
				sun.direction[1] = d.GetY();
				sun.direction[2] = d.GetZ();
				if (_sunAcquired) { _scene.GetDirectionalLightFeature().ReleaseLight(_sunHandle); }
				_sunHandle = _scene.GetDirectionalLightFeature().AcquireLight(sun, false);
				_sunAcquired = true;
			}

			void SetCamera(const Vector3f& positionWs) noexcept { _cameraWs = positionWs; }

			/** 1 フレーム submit。時刻は固定(雲の形を動かさない)、frameIndex だけ進める。 */
			CloudFrameCost RunFrame()
			{
				const uint64_t frame{ _frame++ };
				_system.GetDevice().BeginFrame();
				_profiler.BeginFrame();
				_system.GetUploads().RetireCompleted();
				_system.GetUploads().Flush();

				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), _cameraWs) };
				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(
					1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f));
				view.SetViewId(1);
				view.SetNearPlane(0.1f);
				view.SetTimeSeconds(kFixedTimeSeconds); // 風・進化を止める(位相は frameIndex だけが進む)
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				view.SetSettings(viewSettings);
				view.SetFrameIndex(frame);

				PerViewConstants perView{};
				perView.viewProj = view.GetViewProj();
				perView.invViewProj = view.GetViewProj().InverseFast();
				perView.cameraWorldPos = _cameraWs;
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = static_cast<uint32_t>(frame);
				const rhi::TransientAllocation viewConstants{
					_system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);

				RenderGraph graph{ _system.GetDevice(), _pool, &_profiler, &_tasks };
				(void)_system.GetOrCreateViewportPipeline(1).Render(graph, &_scene, view,
					_system.GetOrCreateViewState(1));
				graph.Compile();
				_lastSync = graph.Execute();
				_system.GetDevice().EndFrame();
				return CollectCloudCost(_profiler);
			}

			void Drain()
			{
				_system.GetDevice().WaitCpu(_lastSync);
				_system.GetDevice().WaitIdle();
			}

		private:
			static constexpr double kFixedTimeSeconds{ 12.0 };

			RenderSystem& _system;
			RenderScene& _scene;
			RenderGraphResourcePool& _pool;
			TaskSystem& _tasks;
			RenderGraphProfiler& _profiler;
			Vector3f _cameraWs{ 0.0f, 2.0f, -2.0f };
			DirectionalLightHandle _sunHandle{};
			bool _sunAcquired{ false };
			uint64_t _frame{ 0 };
			rhi::SyncPoint _lastSync{};
		};

		/** 1 構成 = コンソール設定 + 太陽方向。交互に測るので切り替えは毎回行う。 */
		struct Scenario final
		{
			const char* label;
			const char8_t* gridCommand;
			Vector3f sunDirection;
		};

		/** ウォームアップを捨て、周期の整数倍だけ集計した平均を返す(1 反復ぶん)。 */
		[[nodiscard]] CloudFrameCost MeasureOnce(CloudCostHarness& harness)
		{
			for (uint32_t i = 0; i < kWarmupFrames; ++i) { (void)harness.RunFrame(); }
			std::vector<double> march{};
			std::vector<double> grid{};
			march.reserve(kMeasureFrames);
			grid.reserve(kMeasureFrames);
			for (uint32_t i = 0; i < kMeasureFrames; ++i)
			{
				const CloudFrameCost cost{ harness.RunFrame() };
				march.push_back(cost.rayMarchMs);
				grid.push_back(cost.sunGridMs);
			}
			harness.Drain();
			return CloudFrameCost{ .rayMarchMs = Mean(march), .sunGridMs = Mean(grid) };
		}

		[[nodiscard]] double Median(std::vector<double> values) { return Percentile(std::move(values), 0.5); }

		/** 構成を回しながら kRepetitions 回測り、構成ごとの中央値と最小値を出す。 */
		void RunScenarios(CloudCostHarness& harness, ConsoleRegistry& console, const std::vector<Scenario>& scenarios)
		{
			std::vector<std::vector<double>> march(scenarios.size());
			std::vector<std::vector<double>> grid(scenarios.size());
			for (uint32_t r = 0; r < kRepetitions; ++r)
			{
				for (size_t i = 0; i < scenarios.size(); ++i)
				{
					(void)console.Execute(scenarios[i].gridCommand);
					harness.SetSun(scenarios[i].sunDirection, 4.0f);
					const CloudFrameCost cost{ MeasureOnce(harness) };
					march[i].push_back(cost.rayMarchMs);
					grid[i].push_back(cost.sunGridMs);
				}
			}
			for (size_t i = 0; i < scenarios.size(); ++i)
			{
				std::printf("[cloud cost] %-22s march med %6.3f min %6.3f  grid med %6.3f min %6.3f ms (n=%u)\n",
					scenarios[i].label, Median(march[i]), Percentile(march[i], 0.0),
					Median(grid[i]), Percentile(grid[i], 0.0), kRepetitions);
			}
		}
	}

	// 定常状態: グリッド内外・太陽高度・グリッド有無で march と焼き込みの GPU 時間を出す。
	// グリッド外の明示積分がどれだけ効くかは、この表の差分で読む。
	// 計測用(合否判定なし)= opt-in。Verify.ps1 の全テスト実行では走らない(RendererTests の時間の約 3 分の 1 を占めていた):
	//   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=CloudPerformance.*
	TEST(CloudPerformance, DISABLED_SteadyStateCostAcrossSunAndGrid)
	{
		std::unique_ptr<rhi::Device> device{ CreateBenchDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"CloudPerfTest" } };
		RenderGraphProfiler profiler{ system.GetDevice() };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.VisBuffer 1");
		(void)console.Execute(u8"r.AA 0");
		(void)console.Execute(u8"r.AutoExposure 0"); // 露出を固定(適応で明るさが動くと比較にならない)
		(void)console.Execute(u8"r.SSR 0");
		(void)console.Execute(u8"r.VolumetricFog 0");
		(void)console.Execute(u8"r.VolumetricClouds 1");
		(void)console.Execute(u8"r.VolumetricClouds.ResolutionDivisor 4");
		(void)console.Execute(u8"r.VolumetricClouds.SunGridSlices 2");

		VolumetricCloudsParams clouds{};
		clouds.weather.evolutionSpeed = 0.0f; // 天候の進化を止める
		clouds.weather.windSpeedMps = 0.0f;   // 風を止める
		scene.GetVolumetricCloudsFeature().SetParameters(clouds);
		scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

		CloudCostHarness harness{ system, scene, pool, taskSystem, profiler };
		harness.SetCamera(Vector3f{ 0.0f, 2.0f, -2.0f });

		// 太陽が高い = 斜光路が短く末尾積分の点数が下限。低い = 上限側で明示積分が一番効く条件。
		const Vector3f sunHigh{ 0.20f, -0.96f, 0.20f };
		const Vector3f sunLow{ 0.30f, -0.06f, 0.95f };
		RunScenarios(harness, console, {
			Scenario{ "sunGrid=1 sun=high", u8"r.VolumetricClouds.SunGrid 1", sunHigh },
			Scenario{ "sunGrid=1 sun=low",  u8"r.VolumetricClouds.SunGrid 1", sunLow },
			Scenario{ "sunGrid=0 sun=high", u8"r.VolumetricClouds.SunGrid 0", sunHigh },
			Scenario{ "sunGrid=0 sun=low",  u8"r.VolumetricClouds.SunGrid 0", sunLow },
		});
		(void)console.Execute(u8"r.VolumetricClouds.SunGrid 1");
		// 雲の中の歩幅を 2023 年の式にしたときの費用(StepModel 1。既定は 0)。
		RunScenarios(harness, console, {
			Scenario{ "stepModel=0 sun=high", u8"r.VolumetricClouds.StepModel 0", sunHigh },
			Scenario{ "stepModel=1 sun=high", u8"r.VolumetricClouds.StepModel 1", sunHigh },
			Scenario{ "stepModel=0 sun=low",  u8"r.VolumetricClouds.StepModel 0", sunLow },
			Scenario{ "stepModel=1 sun=low",  u8"r.VolumetricClouds.StepModel 1", sunLow },
		});
		(void)console.Execute(u8"r.VolumetricClouds.StepModel 0");
	}

	// 設定変更で完成グリッドを捨てた直後の推移。既定 2 スライス/フレームなら 32 スライス = 16 フレームで復帰する。
	// 単フレームの HUD 値では見えない窓なので、フレームごとの生の値を出す。
	TEST(CloudPerformance, DISABLED_SettingsChangeRecoveryTrace)
	{
		std::unique_ptr<rhi::Device> device{ CreateBenchDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"CloudPerfTrace" } };
		RenderGraphProfiler profiler{ system.GetDevice() };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.VisBuffer 1");
		(void)console.Execute(u8"r.AA 0");
		(void)console.Execute(u8"r.AutoExposure 0");
		(void)console.Execute(u8"r.SSR 0");
		(void)console.Execute(u8"r.VolumetricFog 0");
		(void)console.Execute(u8"r.VolumetricClouds 1");
		(void)console.Execute(u8"r.VolumetricClouds.ResolutionDivisor 4");
		(void)console.Execute(u8"r.VolumetricClouds.SunGrid 1");
		(void)console.Execute(u8"r.VolumetricClouds.SunGridSlices 2");

		VolumetricCloudsParams clouds{};
		clouds.weather.evolutionSpeed = 0.0f;
		clouds.weather.windSpeedMps = 0.0f;
		scene.GetVolumetricCloudsFeature().SetParameters(clouds);
		scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

		CloudCostHarness harness{ system, scene, pool, taskSystem, profiler };
		harness.SetCamera(Vector3f{ 0.0f, 2.0f, -2.0f });
		harness.SetSun(Vector3f{ 0.30f, -0.06f, 0.95f }, 4.0f); // 低い太陽 = 差が一番大きい条件

		// グリッドが完成して定常になるまで回す(32 スライス / 2 = 16 フレーム + 余裕)。
		for (uint32_t i = 0; i < kWarmupFrames + 2 * kSubPixelCycle; ++i) { (void)harness.RunFrame(); }
		std::vector<double> before{};
		for (uint32_t i = 0; i < kSubPixelCycle; ++i) { before.push_back(harness.RunFrame().TotalMs()); }

		// 消散を変える = 完成キャッシュを捨てる経路(VolumetricCloudsPass の _sunGridRestartPending)。
		clouds.settings.extinction *= 1.5f;
		scene.GetVolumetricCloudsFeature().SetParameters(clouds);

		constexpr uint32_t kTraceFrames{ 40 };
		std::vector<double> trace{};
		trace.reserve(kTraceFrames);
		for (uint32_t i = 0; i < kTraceFrames; ++i) { trace.push_back(harness.RunFrame().TotalMs()); }
		harness.Drain();

		std::printf("[cloud trace] steady before change: mean %6.3f ms (p95 %6.3f)\n",
			Mean(before), Percentile(before, 0.95));
		for (uint32_t i = 0; i < kTraceFrames; ++i)
		{
			std::printf("[cloud trace]   +%02u  %6.3f ms\n", i, trace[i]);
		}
		std::printf("[cloud trace] after change: mean %6.3f ms (p95 %6.3f)  last16 mean %6.3f ms\n",
			Mean(trace), Percentile(trace, 0.95),
			Mean(std::vector<double>{ trace.end() - kSubPixelCycle, trace.end() }));
	}
}
