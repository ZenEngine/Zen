#include "TestBenchDevice.h" // 計測用のデバイス(検証なし)
#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Hal/PlatformInstant.h> // CPU のフレーム間隔(CPU 律速か GPU 律速かの切り分け)
#include <ZnCore/Misc/Path.h>  // PathOps::Combine(rg.json の出力先)
#include <ZnCore/Misc/Paths.h> // Paths::SavedDirectory
#include <ZnCore/Tasks/TaskSystem.h>
#include "Shadow/ShadowCascadeFit.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Matrix44.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cinttypes> // PRIu64
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// async compute の効果測定(合否なし・数値レポートのみ)。実 cooked シーン(Sponza)で各 async の on/off を
// **交互に**回し(GPU クロック/温度の時間変動を構成間の差に混ぜない = cloud-perf-image-ab-harness と同じ規律)、
// RenderGraphProfiler の GPU 壁時計(グラフィックスキュー先頭→末尾 = 重なりを二重に数えない実時間)の中央値を比べる。
// 計測の前に GPU が定常になるまで待つ(負荷を掛け始めてから数秒は全パスが一様に約 5 倍遅い。本文の「定常化待ち」)。
// 「async にしても重なる相手が無ければ得は無い」の検証用: SSAO は Shadow ラスタと、Bloom ピラミッドは DOF/MB と重なるはず。
// 併せて各構成の最終フレームのキュー別パス時間と rg.json を出し、「どのパスが compute へ行き、何と重なったか」を
// 壁時計の差と突き合わせる(Docs/Design/VeniceGpuGapPlan.md §1 計測)。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		double Median(std::vector<double>& values)
		{
			std::sort(values.begin(), values.end());
			return values.empty() ? 0.0 : values[values.size() / 2];
		}

		/** 全サンプルを 1 行に出す(分布の確認用。並べ替えは呼び手が済ませる)。 */
		void PrintSamples(const char* label, const std::vector<double>& values)
		{
			std::printf("[asyncbench]   %s(n=%zu):", label, values.size());
			for (const double value : values)
			{
				std::printf(" %.2f", value);
			}
			std::printf("\n");
		}

		/** 1 構成の計測窓のサンプル(採取順)。 */
		struct ConfigSamples final
		{
			std::vector<double> gpuMs{};         // プロファイラの GPU 壁時計(MaxFramesInFlight 前のフレームの値)
			std::vector<double> gpuPassSumMs{};  // 同じフレームの graphics キューのパス合計(壁時計との差 = パスの間で GPU が空いた時間)
			std::vector<double> cpuIntervalMs{}; // 連続するフレーム開始の CPU 間隔(CPU 律速なら GPU 壁時計はこれに近づく)
		};

		const char* QueueName(const rhi::CommandQueueType queue)
		{
			switch (queue)
			{
			case rhi::CommandQueueType::Graphics: return "graphics";
			case rhi::CommandQueueType::Compute: return "compute";
			case rhi::CommandQueueType::Copy: return "copy";
			default: return "?";
			}
		}

		struct BenchConfig final
		{
			const char* name;
			const char8_t* commands[4]; // nullptr 終端
		};

		/**
		* 実際の既定へ戻すコマンド(後始末)。nullptr 終端。値は各 CVar の既定(PipelineCommon.cpp / VisBufferResolvePass.cpp)と
		* 揃えること: SSAO / Bloom の async は既定 Off(2026-09-22 実測: RTX 級 GPU の Sponza 1080p で +0.1〜0.2 ms 悪化)、
		* VisBuffer リゾルブと影の meshlet カリングの async は既定 On(リゾルブは 2026-10-05 実測で −0.8〜0.97 ms。
		* 2 つは排他 = CollectNode がリゾルブ async のとき影のカリングをグラフィックスへ戻す)。
		*/
		constexpr const char8_t* kBenchResetCommands[]{
			u8"r.SSAO.Async 0", u8"r.Bloom.Async 0", u8"r.VisBuffer.ResolveAsync 1", u8"r.Shadow.Meshlet.Async 1", nullptr };

		/** 1 構成の最終フレームの内訳(プロファイラの回収は MaxFramesInFlight 遅れ = その構成の計測窓の末尾のフレーム)。 */
		struct FinalFrameBreakdown final
		{
			std::vector<RenderGraphProfiler::PassTiming> timings{};
			double gpuFrameMs{ 0.0 };
			std::string jsonPath{}; // rg.json の書き出し先(空 = 書けなかった)
		};

		/**
		* 交互測定の本体。configs を 1 ラウンドずつ kRounds 回まわし、GPU 壁時計の中央値を比べる。
		* resolveBuckets = cooked メッシュをこの数の別リゾルブ PSO(= 別バケット)へ振り分ける(1 = 単一マテリアル)。
		* fileTag = rg.json のファイル名(Saved/RendererTests/asyncbench_<fileTag>_c<構成番号>.rg.json)。
		*/
		void RunAsyncComputeBenchmark(const BenchConfig* configs, const size_t configCount, const uint32_t resolveBuckets,
			const char* fileTag)
		{
			const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
			if (cookedDir.empty())
			{
				GTEST_SKIP() << "Cooked ディレクトリなし";
			}
			std::unique_ptr<rhi::Device> device{ CreateBenchDevice() };
			if (!device)
			{
				GTEST_SKIP() << "RHI デバイスを生成できません。";
			}
			// rg.json の出力先(MeshletVisBufferTest の async_cull_queue.json と同じ場所。IO は std::filesystem)。
			const Path outputDirectory{ PathOps::Combine(Paths::SavedDirectory(), u8"RendererTests") };
			{
				std::error_code ec{};
				std::filesystem::create_directories(std::filesystem::path{ std::u8string_view{ outputDirectory.c_str() } }, ec);
			}
			{
				RenderSystem system{ std::move(device) };
				RenderScene scene{ system };
				RenderGraphResourcePool pool{ system.GetDevice() };
				RenderGraphProfiler profiler{ system.GetDevice() };
				TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"AsyncComputeBench" } };
				scene.GetMeshFeature().SetTaskSystem(&taskSystem);

				ConsoleRegistry& console{ ConsoleRegistry::Get() };
				// 実機既定に寄せつつ、重ねる相手を確実に用意する: 影 ON(SSAO の相手)、DOF 強制 ON + モーションブラー(Bloom の相手)。
				(void)console.Execute(u8"r.AA 1");
				(void)console.Execute(u8"r.VolumetricClouds 0");
				(void)console.Execute(u8"r.AutoExposure 1");
				(void)console.Execute(u8"r.VisBuffer 1");
				(void)console.Execute(u8"r.Shadow 1");
				(void)console.Execute(u8"r.SSAO.Quality 3");
				(void)console.Execute(u8"r.DOF 2");
				(void)console.Execute(u8"r.SSR 1");

				GpuMaterial defaultMaterial{};
				defaultMaterial.baseColor[0] = defaultMaterial.baseColor[1] = defaultMaterial.baseColor[2] = 0.8f;
				defaultMaterial.baseColor[3] = 1.0f;
				defaultMaterial.roughness = 0.8f;
				const uint32_t paramOffset{ scene.GetMaterialSystem().RegisterBlock(Span<const std::byte>{
					reinterpret_cast<const std::byte*>(&defaultMaterial), sizeof(defaultMaterial) }) };

				GpuDirectionalLight sun{};
				sun.intensity = 4.0f;
				sun.direction[0] = 0.3f;
				sun.direction[1] = -0.8f;
				sun.direction[2] = 0.5f;
				(void)scene.GetDirectionalLightFeature().AcquireLight(sun, true);

				MaterialShaderCache materialShaders{ system.GetDevice(), system.GetShaderLibrary() };
				MeshMaterialBinding binding{};
				binding.pipeline = materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = materialShaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.paramOffset = paramOffset;
				binding.rtDefaultMaterialLayout = true;
				// 実シーンのマテリアル数を模す: 同じ既定 CS から別 PSO(= 別バケット)を作ってメッシュを振り分ける。
				std::vector<MeshMaterialBinding> bindings{ binding };
				for (uint32_t bucket{ 1 }; bucket < resolveBuckets; ++bucket)
				{
					MeshMaterialBinding distinct{ binding };
					distinct.resolvePipeline = materialShaders.GetOrCreate("async-bench-bucket-" + std::to_string(bucket),
						system.GetShaderLibrary().GetBytecode("Passes.VisBufferResolve", "CsVisBufferResolveDefault"),
						MaterialVertexPath::VisBufferResolve);
					bindings.push_back(distinct);
				}

				std::vector<StaticMeshRenderResource> resources{};
				Vector3f boundsMin{ 1e30f, 1e30f, 1e30f };
				Vector3f boundsMax{ -1e30f, -1e30f, -1e30f };
				for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
				{
					if (entry.path().extension() != L".znasset")
					{
						continue;
					}
					RenderMeshData meshData{};
					if (!ReadMeshAssetFile(entry.path().u8string().c_str(), meshData) || meshData.meshletLods.empty())
					{
						continue;
					}
					boundsMin = Vector3f{ (std::min)(boundsMin.GetX(), meshData.boundsMin.GetX()), (std::min)(boundsMin.GetY(), meshData.boundsMin.GetY()), (std::min)(boundsMin.GetZ(), meshData.boundsMin.GetZ()) };
					boundsMax = Vector3f{ (std::max)(boundsMax.GetX(), meshData.boundsMax.GetX()), (std::max)(boundsMax.GetY(), meshData.boundsMax.GetY()), (std::max)(boundsMax.GetZ(), meshData.boundsMax.GetZ()) };
					resources.push_back(StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), meshData, u8"AsyncBenchMesh"));
				}
				if (resources.empty())
				{
					system.GetUploads().Flush();
					GTEST_SKIP() << "meshlet 付き cooked メッシュなし";
				}
				system.GetUploads().Flush();
				for (size_t i{ 0 }; i < resources.size(); ++i)
				{
					(void)scene.GetMeshFeature().AcquireMesh(resources[i], { bindings[i % bindings.size()] }, Matrix44f::Identity);
				}

				const Vector3f center{ (boundsMin + boundsMax) * 0.5f };
				const Vector3f extent{ (boundsMax - boundsMin) * 0.5f };
				const bool longX{ extent.GetX() >= extent.GetZ() };
				const Vector3f eye{ longX
					? Vector3f{ center.GetX() - extent.GetX() * 0.6f, center.GetY(), center.GetZ() }
					: Vector3f{ center.GetX(), center.GetY(), center.GetZ() - extent.GetZ() * 0.6f } };
				const Vector3f right{ longX ? Vector3f{ 0.0f, 0.0f, -1.0f } : Vector3f{ 1.0f, 0.0f, 0.0f } };
				const Vector3f up{ 0.0f, 1.0f, 0.0f };
				const Vector3f back{ longX ? Vector3f{ -1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 0.0f, -1.0f } };
				const Matrix44f worldToView{ MakeLightView(right, up, back, eye) };

				constexpr uint32_t kWidth{ 1920 };
				constexpr uint32_t kHeight{ 1080 };
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
					1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };

				uint64_t frameIndex{ 1 };
				rhi::SyncPoint lastSync{};
				// 1 フレーム: 記録 → submit → 次フレームへ(CPU 待ちなし = 実機同様の重なり)。GPU 壁時計はプロファイラが
				// MaxFramesInFlight 遅れで回収するので、ウォームアップ後の各フレームの値を集める。
				// exportJsonPath != nullptr なら最後のフレームのグラフを rg.json に書く(Compile 後・Execute 前。gpuTimings は
				// プロファイラの直近の回収値 = MaxFramesInFlight 前のフレーム。パスとは表示名で対応付く)。
				PlatformInstant previousFrameStart{ PlatformInstant::Now() };
				const auto runFrames = [&](const uint32_t frames, ConfigSamples* outSamples, const Path* exportJsonPath)
				{
					for (uint32_t frame{ 0 }; frame < frames; ++frame)
					{
						const PlatformInstant frameStart{ PlatformInstant::Now() };
						if (outSamples != nullptr)
						{
							outSamples->cpuIntervalMs.push_back(
								static_cast<double>(frameStart.DurationSince(previousFrameStart).AsNanoSeconds()) * 1.0e-6);
						}
						previousFrameStart = frameStart;
						system.GetDevice().BeginFrame();
						profiler.BeginFrame();
						system.GetUploads().RetireCompleted();

						RenderView view{};
						view.SetDimensions(kWidth, kHeight);
						view.SetViewTransforms(worldToView, viewToClip);
						view.SetViewId(1);
						view.SetFrameIndex(++frameIndex);
						view.SetPrevViewProj(view.GetViewProj());
						RenderViewSettings viewSettings{};
						viewSettings.showGrid = false;
						view.SetSettings(viewSettings);

						PerViewConstants perView{};
						perView.viewProj = view.GetViewProj();
						perView.invViewProj = view.GetViewProj().InverseFast();
						perView.cameraWorldPos = eye;
						perView.prevViewProj = perView.viewProj;
						perView.prevInvViewProj = perView.invViewProj;
						perView.invViewProjUnjittered = perView.invViewProj;
						perView.frameIndex = 0;
						const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
						std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
						view.SetViewConstants(viewConstants.gpuAddress);

						RenderGraph graph{ system.GetDevice(), pool, &profiler, &taskSystem };
						(void)system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1));
						graph.Compile();
						if (exportJsonPath != nullptr && frame + 1 == frames && !graph.ExportJson(exportJsonPath->c_str()))
						{
							std::printf("[asyncbench] rg.json の書き出しに失敗: %s\n", reinterpret_cast<const char*>(exportJsonPath->c_str()));
						}
						lastSync = graph.Execute();
						system.GetDevice().EndFrame();
						if (outSamples != nullptr && profiler.GetLatestGpuFrameMs() > 0.0)
						{
							outSamples->gpuMs.push_back(profiler.GetLatestGpuFrameMs());
							double graphicsPassSum{ 0.0 };
							for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
							{
								graphicsPassSum += (timing.queue == rhi::CommandQueueType::Graphics) ? timing.milliseconds : 0.0;
							}
							outSamples->gpuPassSumMs.push_back(graphicsPassSum);
						}
					}
				};

				const auto applyConfig = [&](const size_t c)
				{
					for (const char8_t* const* cmd = configs[c].commands; *cmd != nullptr; ++cmd)
					{
						(void)console.Execute(*cmd);
					}
				};
				const auto secondsSince = [](const PlatformInstant& start)
				{
					return static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9;
				};
				const auto videoMemoryMb = [&](uint64_t& outUsage, uint64_t& outBudget)
				{
					constexpr uint64_t kMB{ 1024ull * 1024ull };
					const rhi::VideoMemoryStatus& status{ system.GetDevice().GetVideoMemoryStatus() };
					outUsage = status.usageBytes / kMB;
					outBudget = status.budgetBytes / kMB;
				};

				// ---- 定常化待ち(計測の前に GPU を定常状態へ) ----
				// 描き始めてから 3.5〜4.5 秒間は特定のパスだけが桁違いに遅い(2026-10-12 実測: RTX 3070 / Sponza 1080p / Debug・Profile とも。
				// 1 フレーム 24〜26 ms → その後 5 ms。SsrClassify 0.067 → 17 ms(×250)、SsrResolve / SsrTemporal ×20、DeferredLighting ×8、
				// TaaResolve ×3、ShadowCascade3 ×3、他のパスは ×1.0。パス合計 = 壁時計、CPU はフェンス待ち = GPU 律速。nvidia-smi では
				// P0 / 1935 MHz のまま。切り替わりの瞬間に GPU のメモリ使用量が +128 MiB 増え、電力が 95 W → 165 W へ上がる(2 run とも)。
				// = 一時テクスチャのヒープ(SSR の交点 / 履歴、TAA 履歴、影の cascade 3 など)が最初の数秒はシステムメモリ側に置かれ、
				// OS が VRAM へ移した時点で速くなる、と見るのが一番整合する(PCIe 越しの書き 16 MB ≈ 17 ms、読み ≈ 0.6 ms。
				// どのヒープがどこにあるかは直接は観測していない)。6 フレームのウォームアップでは足りず、最初の 1〜2 往復がこの
				// 「遅い定常」を拾って中央値が 5 倍になった。遅い定常も窓の中では安定(±2%)なので「連続 2 窓が一致」だけでは抜けられない
				// = 最低時間を併用する。最低時間は GPU 壁時計の積算で数える(壁時計だと初回の PSO 生成など CPU の停止 = GPU が空いている
				// 時間を数えてしまう)。
				constexpr uint32_t kSteadyWindowFrames{ 24 };
				constexpr double kSteadyMinGpuSeconds{ 10.0 }; // 実測の遅い期間(最長 4.5 秒)の 2 倍強
				constexpr double kSteadyMaxWallSeconds{ 90.0 }; // ここまでに揃わなければ警告して計測へ進む(ハングしない)
				constexpr double kSteadyTolerance{ 0.03 };      // 同じ構成の連続 2 窓の中央値の差(速い定常の窓間のばらつきは ≤1%)
				std::vector<RenderGraphProfiler::PassTiming> firstWindowTimings{}; // 窓 0 末尾のパス内訳(定常化前の姿。後で計測と比べる)
				double firstWindowGpuMs{ 0.0 };
				{
					const PlatformInstant steadyStart{ PlatformInstant::Now() };
					std::vector<double> previousMedian(configCount, 0.0);
					std::vector<bool> stable(configCount, false);
					double gpuBusySeconds{ 0.0 };
					bool steady{ false };
					for (uint32_t window{ 0 }; !steady; ++window)
					{
						const size_t c{ window % configCount };
						applyConfig(c);
						ConfigSamples warm{};
						runFrames(kSteadyWindowFrames, &warm, nullptr);
						if (window == 0)
						{
							firstWindowTimings = profiler.GetLatestTimings();
							firstWindowGpuMs = profiler.GetLatestGpuFrameMs();
						}
						for (const double gpuMs : warm.gpuMs)
						{
							gpuBusySeconds += gpuMs * 1.0e-3;
						}
						const double median{ Median(warm.gpuMs) };
						const double elapsed{ secondsSince(steadyStart) };
						stable[c] = previousMedian[c] > 0.0 && std::abs(median - previousMedian[c]) <= kSteadyTolerance * median;
						// 値が動いた窓(と最初の数窓)だけ出す(遅い定常 → 速い定常の移り変わりと、そのとき重いパスが分かる)。
						if (!stable[c] || window < 2 * configCount)
						{
							uint64_t usageMb{ 0 };
							uint64_t budgetMb{ 0 };
							videoMemoryMb(usageMb, budgetMb);
							std::printf("[asyncbench] 定常化待ち 窓 %u (%s): GPU 壁時計中央値 %.3f ms(前の窓 %.3f ms、GPU 積算 %.1f 秒 / 経過 %.1f 秒、VRAM 使用 %" PRIu64 " MB / 予算 %" PRIu64 " MB)\n",
								window, configs[c].name, median, previousMedian[c], gpuBusySeconds, elapsed, usageMb, budgetMb);
							// 窓の末尾のフレームで重いパス上位 5(同名は合算せずそのまま)。
							std::vector<RenderGraphProfiler::PassTiming> top{ profiler.GetLatestTimings() };
							std::sort(top.begin(), top.end(), [](const RenderGraphProfiler::PassTiming& a, const RenderGraphProfiler::PassTiming& b) { return a.milliseconds > b.milliseconds; });
							std::printf("[asyncbench]   末尾フレーム %.3f ms の上位:", profiler.GetLatestGpuFrameMs());
							for (size_t i{ 0 }; i < top.size() && i < 5; ++i)
							{
								std::printf(" [%s] %s %.3f", QueueName(top[i].queue), reinterpret_cast<const char*>(top[i].passName.c_str()), top[i].milliseconds);
							}
							std::printf("\n");
						}
						previousMedian[c] = median;
						const bool allStable{ std::all_of(stable.begin(), stable.end(), [](const bool value) { return value; }) };
						steady = gpuBusySeconds >= kSteadyMinGpuSeconds && allStable;
						if (!steady && elapsed >= kSteadyMaxWallSeconds)
						{
							std::printf("[asyncbench] 警告: %.0f 秒待っても GPU 壁時計が定常にならない(以下の中央値は時間変動を含む)\n", kSteadyMaxWallSeconds);
							break;
						}
					}
					std::printf("[asyncbench] 定常化 %.1f 秒(GPU 積算 %.0f 秒以上 + 全構成で連続 2 窓の中央値が %.0f%% 以内)\n",
						secondsSince(steadyStart), kSteadyMinGpuSeconds, kSteadyTolerance * 100.0);
				}

				constexpr uint32_t kRounds{ 4 };
				constexpr uint32_t kWarmFrames{ 6 };
				constexpr uint32_t kMeasureFrames{ 24 };
				static_assert(kMeasureFrames > rhi::MaxFramesInFlight, "最終フレームの内訳が同じ構成の計測窓に収まること");
				std::vector<ConfigSamples> roundSamples(configCount * kRounds); // [c * kRounds + round]
				std::vector<FinalFrameBreakdown> finals(configCount);
				// 交互測定: 全構成を 1 ラウンドとして kRounds 回。各構成の切替後はウォームアップを捨てる。
				// 最終ラウンドの計測窓の末尾で、構成ごとの内訳(キュー別のパス時間)と rg.json を取る。
				for (uint32_t round{ 0 }; round < kRounds; ++round)
				{
					const bool lastRound{ round + 1 == kRounds };
					for (size_t c{ 0 }; c < configCount; ++c)
					{
						applyConfig(c);
						runFrames(kWarmFrames, nullptr, nullptr);
						ConfigSamples& samples{ roundSamples[c * kRounds + round] };
						if (!lastRound)
						{
							runFrames(kMeasureFrames, &samples, nullptr);
							continue;
						}
						const std::string jsonName{ std::string{ "asyncbench_" } + fileTag + "_c" + std::to_string(c) + ".rg.json" };
						const Path jsonPath{ PathOps::Combine(outputDirectory, reinterpret_cast<const char8_t*>(jsonName.c_str())) };
						runFrames(kMeasureFrames, &samples, &jsonPath);
						finals[c].timings = profiler.GetLatestTimings();
						finals[c].gpuFrameMs = profiler.GetLatestGpuFrameMs();
						finals[c].jsonPath = std::string{ reinterpret_cast<const char*>(jsonPath.c_str()) };
					}
				}
				system.GetDevice().WaitCpu(lastSync);
				system.GetDevice().WaitIdle();

				std::printf("[asyncbench] %ux%u  Sponza cooked  SSAO High + DOF 強制 ON + MB + SSR + TAA  リゾルブバケット %u  GPU 壁時計(ms)中央値\n",
					kWidth, kHeight, resolveBuckets);
				// 分布(採取順と昇順)・往復ごとの中央値・CPU のフレーム間隔。中央値だけでは「一部の往復が別の値を拾っている」のが見えない。
				std::vector<ConfigSamples> samples(configCount); // 全往復の連結
				std::vector<bool> drifted(configCount, false);  // 往復間で値が動いた(時間変動を拾った)構成
				constexpr double kDriftTolerance{ 0.10 };
				for (size_t c{ 0 }; c < configCount; ++c)
				{
					std::vector<double> roundMedians{};
					for (uint32_t round{ 0 }; round < kRounds; ++round)
					{
						const ConfigSamples& part{ roundSamples[c * kRounds + round] };
						samples[c].gpuMs.insert(samples[c].gpuMs.end(), part.gpuMs.begin(), part.gpuMs.end());
						samples[c].gpuPassSumMs.insert(samples[c].gpuPassSumMs.end(), part.gpuPassSumMs.begin(), part.gpuPassSumMs.end());
						samples[c].cpuIntervalMs.insert(samples[c].cpuIntervalMs.end(), part.cpuIntervalMs.begin(), part.cpuIntervalMs.end());
						std::vector<double> roundGpu{ part.gpuMs };
						roundMedians.push_back(Median(roundGpu));
					}
					std::printf("[asyncbench] %s のサンプル\n", configs[c].name);
					PrintSamples("GPU 壁時計 採取順", samples[c].gpuMs);
					std::vector<double> sorted{ samples[c].gpuMs };
					std::sort(sorted.begin(), sorted.end());
					PrintSamples("GPU 壁時計 昇順", sorted);
					PrintSamples("graphics パス合計 採取順", samples[c].gpuPassSumMs);
					std::vector<double> cpuSorted{ samples[c].cpuIntervalMs };
					std::sort(cpuSorted.begin(), cpuSorted.end());
					PrintSamples("CPU フレーム間隔 昇順", cpuSorted);
					PrintSamples("往復ごとの GPU 壁時計中央値", roundMedians);
					const double overall{ sorted.empty() ? 0.0 : sorted[sorted.size() / 2] };
					for (const double roundMedian : roundMedians)
					{
						drifted[c] = drifted[c] || std::abs(roundMedian - overall) > kDriftTolerance * overall;
					}
				}
				const double base{ Median(samples[0].gpuMs) };
				for (size_t c{ 0 }; c < configCount; ++c)
				{
					const double ms{ Median(samples[c].gpuMs) };
					const double cpuMs{ Median(samples[c].cpuIntervalMs) };
					std::printf("[asyncbench] %s : %.3f ms  (%+.3f ms vs %s, n=%zu)  CPU フレーム間隔中央値 %.3f ms%s\n",
						configs[c].name, ms, ms - base, configs[0].name, samples[c].gpuMs.size(), cpuMs,
						drifted[c] ? "  ※往復間で 10% 超の変動 = 時間変動を拾っている(この中央値を採否に使わない)" : "");
				}

				// 定常化前(窓 0 の末尾 = 構成 0)と計測(構成 0 の最終フレーム)のパス内訳の比。遅い定常が全パス一様(クロック・帯域の類)か
				// 特定のパス(シェーダ・常駐化の類)かを見る。1.5 倍以上違うときだけ出す(同名パスは合算)。
				if (firstWindowGpuMs > 0.0 && finals[0].gpuFrameMs > 0.0
					&& (firstWindowGpuMs > 1.5 * finals[0].gpuFrameMs || finals[0].gpuFrameMs > 1.5 * firstWindowGpuMs))
				{
					struct PassCompare final
					{
						std::string name;
						double beforeMs;
						double afterMs;
					};
					std::vector<PassCompare> rows{};
					const auto accumulate = [&rows](const std::vector<RenderGraphProfiler::PassTiming>& timings, const bool before)
					{
						for (const RenderGraphProfiler::PassTiming& timing : timings)
						{
							const std::string name{ std::string{ "[" } + QueueName(timing.queue) + "] " + reinterpret_cast<const char*>(timing.passName.c_str()) };
							const auto it{ std::find_if(rows.begin(), rows.end(), [&name](const PassCompare& row) { return row.name == name; }) };
							PassCompare& row{ it != rows.end() ? *it : rows.emplace_back(PassCompare{ name, 0.0, 0.0 }) };
							(before ? row.beforeMs : row.afterMs) += timing.milliseconds;
						}
					};
					accumulate(firstWindowTimings, true);
					accumulate(finals[0].timings, false);
					std::sort(rows.begin(), rows.end(), [](const PassCompare& a, const PassCompare& b) { return a.beforeMs > b.beforeMs; });
					std::printf("[asyncbench] 定常化前(窓 0 末尾 %.3f ms)/ 計測(%s 最終フレーム %.3f ms)の上位 12 パス(ms、比):\n",
						firstWindowGpuMs, configs[0].name, finals[0].gpuFrameMs);
					for (size_t i{ 0 }; i < rows.size() && i < 12; ++i)
					{
						const double ratio{ rows[i].afterMs > 0.0 ? rows[i].beforeMs / rows[i].afterMs : 0.0 };
						std::printf("[asyncbench]     %-48s %.3f / %.3f  x%.2f\n", rows[i].name.c_str(), rows[i].beforeMs, rows[i].afterMs, ratio);
					}
				}

				// 各構成の最終フレームの内訳: キュー別の合計(= どのパスが compute へ行ったか)と GPU 壁時計の差(= 重なった時間)、
				// 上位パス、compute キューの全パス。壁時計の中央値の差を「何が重なったか」で説明するための材料。
				for (size_t c{ 0 }; c < configCount; ++c)
				{
					const FinalFrameBreakdown& breakdown{ finals[c] };
					constexpr size_t kQueueCount{ static_cast<size_t>(rhi::CommandQueueType::Count) };
					double queueMs[kQueueCount]{};
					uint32_t queuePasses[kQueueCount]{};
					double passTotal{ 0.0 };
					std::vector<std::pair<std::string, double>> passes{};
					for (const RenderGraphProfiler::PassTiming& timing : breakdown.timings)
					{
						const size_t queue{ static_cast<size_t>(timing.queue) };
						if (queue < kQueueCount)
						{
							queueMs[queue] += timing.milliseconds;
							++queuePasses[queue];
						}
						passTotal += timing.milliseconds;
						passes.emplace_back(std::string{ "[" } + QueueName(timing.queue) + "] "
							+ reinterpret_cast<const char*>(timing.passName.c_str()), timing.milliseconds);
					}
					std::printf("[asyncbench] %s 最終フレーム(回収は MaxFramesInFlight 遅れ): GPU 壁時計 %.3f ms / パス合計 %.3f ms"
						" = graphics %u パス %.3f ms + compute %u パス %.3f ms + copy %u パス %.3f ms\n",
						configs[c].name, breakdown.gpuFrameMs, passTotal,
						queuePasses[static_cast<size_t>(rhi::CommandQueueType::Graphics)], queueMs[static_cast<size_t>(rhi::CommandQueueType::Graphics)],
						queuePasses[static_cast<size_t>(rhi::CommandQueueType::Compute)], queueMs[static_cast<size_t>(rhi::CommandQueueType::Compute)],
						queuePasses[static_cast<size_t>(rhi::CommandQueueType::Copy)], queueMs[static_cast<size_t>(rhi::CommandQueueType::Copy)]);
					if (!breakdown.jsonPath.empty())
					{
						std::printf("[asyncbench]   rg.json: %s\n", breakdown.jsonPath.c_str());
					}
					std::sort(passes.begin(), passes.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
					std::printf("[asyncbench]   上位 16 パス:\n");
					for (size_t i{ 0 }; i < passes.size() && i < 16; ++i)
					{
						std::printf("[asyncbench]     %-48s %.3f ms\n", passes[i].first.c_str(), passes[i].second);
					}
					if (queuePasses[static_cast<size_t>(rhi::CommandQueueType::Compute)] > 0)
					{
						std::printf("[asyncbench]   compute キューの全パス(宣言順):\n");
						for (const RenderGraphProfiler::PassTiming& timing : breakdown.timings)
						{
							if (timing.queue == rhi::CommandQueueType::Compute)
							{
								std::printf("[asyncbench]     %-48s %.3f ms\n", reinterpret_cast<const char*>(timing.passName.c_str()), timing.milliseconds);
							}
						}
					}
				}

				// 実際の既定へ戻す(kBenchResetCommands の注記を参照。この exe で後に走るテストへ構成を持ち越さない)。
				for (const char8_t* const* cmd = kBenchResetCommands; *cmd != nullptr; ++cmd)
				{
					(void)console.Execute(*cmd);
				}
				(void)console.Execute(u8"r.DOF 1");
				(void)console.Execute(u8"r.SSAO.Quality 2");
				(void)console.Execute(u8"r.AutoExposure 0");
			}
		}
	}

	// 計測用(合否判定なし)= opt-in。Verify.ps1 の全テスト実行では走らない(RendererTests の時間の約 3 分の 1 を占めていた):
	//   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=AsyncComputeBenchmark.*
	// VisBuffer リゾルブ / 影カリングの async は触らない = 実際の既定(リゾルブ async On)のまま。
	TEST(AsyncComputeBenchmark, DISABLED_SsaoAndBloomAsyncOnOffInterleaved)
	{
		const BenchConfig configs[]{
			{ "ssao async0 bloom async0", { u8"r.SSAO.Async 0", u8"r.Bloom.Async 0", nullptr } },
			{ "ssao async1 bloom async0", { u8"r.SSAO.Async 1", u8"r.Bloom.Async 0", nullptr } },
			{ "ssao async0 bloom async1", { u8"r.SSAO.Async 0", u8"r.Bloom.Async 1", nullptr } },
			{ "ssao async1 bloom async1", { u8"r.SSAO.Async 1", u8"r.Bloom.Async 1", nullptr } },
		};
		RunAsyncComputeBenchmark(configs, std::size(configs), 1, "ssaobloom");
	}

	/**
	* VisBuffer コンピュートリゾルブの async(r.VisBuffer.ResolveAsync)と影の meshlet カリングの async(r.Shadow.Meshlet.Async)。
	* 2 つは排他(CollectNode: リゾルブが async なら影のカリングはグラフィックス直列)なので、全 off / リゾルブのみ / 影カリングのみ の
	* 3 構成を交互に回す(既定 = リゾルブのみ)。重ねる相手 = シャドウのラスタ(ShadowNode は G-Buffer 直後)。マテリアル数を模して
	* 24 バケットへ振り分ける(分類 + バケット毎 DispatchIndirect の実コストを見る)。影のカリングが compute へ載る条件は
	* r.Shadow.Meshlet.Occlusion != 1(既定 0 = マルチビュー一括カリング)。
	* 各構成の最終フレームのキュー別パス時間と rg.json で、壁時計の差を「何が compute へ行き、何と重なったか」に分解する
	* (RenderPipeline.md §2-1-g のリゾルブ async の −0.8〜0.97 ms は、両構成とも影カリングが直列なので重なりの利得ではない
	*  = 正体の切り分け。Docs/Design/VeniceGpuGapPlan.md §1)。
	*/
	TEST(AsyncComputeBenchmark, DISABLED_VisBufferResolveAsyncOnOffInterleaved)
	{
		const BenchConfig configs[]{
			{ "resolve async0 shadowcull async0", { u8"r.VisBuffer.ResolveAsync 0", u8"r.Shadow.Meshlet.Async 0", nullptr } },
			{ "resolve async1 shadowcull async0", { u8"r.VisBuffer.ResolveAsync 1", u8"r.Shadow.Meshlet.Async 0", nullptr } },
			{ "resolve async0 shadowcull async1", { u8"r.VisBuffer.ResolveAsync 0", u8"r.Shadow.Meshlet.Async 1", nullptr } },
		};
		RunAsyncComputeBenchmark(configs, std::size(configs), 24, "resolve");
	}
}
