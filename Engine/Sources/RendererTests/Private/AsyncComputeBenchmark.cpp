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
#include <ZnCore/Tasks/TaskSystem.h>
#include "Shadow/ShadowCascadeFit.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Matrix44.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// async compute の効果測定(合否なし・数値レポートのみ)。実 cooked シーン(Sponza)で SSAO / Bloom の async on/off を
// **交互に**回し(GPU クロック/温度の時間変動を構成間の差に混ぜない = cloud-perf-image-ab-harness と同じ規律)、
// RenderGraphProfiler の GPU 壁時計(グラフィックスキュー先頭→末尾 = 重なりを二重に数えない実時間)の中央値を比べる。
// 「async にしても重なる相手が無ければ得は無い」の検証用: SSAO は Shadow ラスタと、Bloom ピラミッドは DOF/MB と重なるはず。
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

		struct BenchConfig final
		{
			const char* name;
			const char8_t* commands[4]; // nullptr 終端
		};

		/** 既定へ戻すコマンド(内訳計測の構成 + 後始末)。nullptr 終端。 */
		constexpr const char8_t* kBenchResetCommands[]{
			u8"r.SSAO.Async 0", u8"r.Bloom.Async 0", u8"r.VisBuffer.ResolveAsync 0", nullptr };

		/**
		* 交互測定の本体。configs を 1 ラウンドずつ kRounds 回まわし、GPU 壁時計の中央値を比べる。
		* resolveBuckets = cooked メッシュをこの数の別リゾルブ PSO(= 別バケット)へ振り分ける(1 = 単一マテリアル)。
		*/
		void RunAsyncComputeBenchmark(const BenchConfig* configs, const size_t configCount, const uint32_t resolveBuckets)
		{
			const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
			if (cookedDir.empty())
			{
				GTEST_SKIP() << "Cooked ディレクトリなし";
			}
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
				const auto runFrames = [&](const uint32_t frames, std::vector<double>* outGpuMs)
				{
					for (uint32_t frame{ 0 }; frame < frames; ++frame)
					{
						system.GetDevice().BeginFrame();
						profiler.BeginFrame();
						system.GetUploads().RetireCompleted();

						RenderView view{};
						view.SetDimensions(kWidth, kHeight);
						view.SetViewTransforms(worldToView, viewToClip);
						view.SetViewId(1);
						view.SetFrameIndex(++frameIndex);
						view.SetPrevViewProj(view.ViewProj());
						RenderViewSettings viewSettings{};
						viewSettings.showGrid = false;
						view.SetSettings(viewSettings);

						PerViewConstants perView{};
						perView.viewProj = view.ViewProj();
						perView.invViewProj = view.ViewProj().InverseFast();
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
						lastSync = graph.Execute();
						system.GetDevice().EndFrame();
						if (outGpuMs != nullptr && profiler.GetLatestGpuFrameMs() > 0.0)
						{
							outGpuMs->push_back(profiler.GetLatestGpuFrameMs());
						}
					}
				};

				constexpr uint32_t kRounds{ 4 };
				constexpr uint32_t kWarmFrames{ 6 };
				constexpr uint32_t kMeasureFrames{ 24 };
				std::vector<std::vector<double>> samples(configCount);
				// 交互測定: 全構成を 1 ラウンドとして kRounds 回。各構成の切替後はウォームアップを捨てる。
				for (uint32_t round{ 0 }; round < kRounds; ++round)
				{
					for (size_t c{ 0 }; c < configCount; ++c)
					{
						for (const char8_t* const* cmd = configs[c].commands; *cmd != nullptr; ++cmd)
						{
							(void)console.Execute(*cmd);
						}
						runFrames(kWarmFrames, nullptr);
						runFrames(kMeasureFrames, &samples[c]);
					}
				}
				system.GetDevice().WaitCpu(lastSync);
				system.GetDevice().WaitIdle();

				// 内訳(全 off 構成の最終フレーム): async 化の候補(VisBuffer カリング/SW ラスタ/影/SSAO/Bloom/DOF)の実コストを並べる
				// = 「重ねる価値がある大きさか」を先に見るため。
				{
					for (const char8_t* const* cmd = kBenchResetCommands; *cmd != nullptr; ++cmd)
					{
						(void)console.Execute(*cmd);
					}
					runFrames(kWarmFrames, nullptr);
					double gpuTotal{ 0.0 };
					std::vector<std::pair<std::string, double>> passes{};
					for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
					{
						gpuTotal += timing.milliseconds;
						passes.emplace_back(std::string{ reinterpret_cast<const char*>(timing.passName.c_str()) }, timing.milliseconds);
					}
					std::sort(passes.begin(), passes.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
					std::printf("[asyncbench] パス内訳(上位 16。パス合計 %.3f ms / GPU 壁時計 %.3f ms)\n", gpuTotal, profiler.GetLatestGpuFrameMs());
					for (size_t i{ 0 }; i < passes.size() && i < 16; ++i)
					{
						std::printf("[asyncbench]   %-40s %.3f ms\n", passes[i].first.c_str(), passes[i].second);
					}
				}
				std::printf("[asyncbench] %ux%u  Sponza cooked  SSAO High + DOF 強制 ON + MB + SSR + TAA  リゾルブバケット %u  GPU 壁時計(ms)中央値\n",
					kWidth, kHeight, resolveBuckets);
				const double base{ Median(samples[0]) };
				for (size_t c{ 0 }; c < configCount; ++c)
				{
					const double ms{ Median(samples[c]) };
					std::printf("[asyncbench] %s : %.3f ms  (%+.3f ms vs 全 off, n=%zu)\n", configs[c].name, ms, ms - base, samples[c].size());
				}
				// 既定へ戻す(2026-09-22 実測: RTX 級 GPU の Sponza 1080p で async は +0.1〜0.2ms 悪化 → 既定 Off)。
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
	TEST(AsyncComputeBenchmark, DISABLED_SsaoAndBloomAsyncOnOffInterleaved)
	{
		const BenchConfig configs[]{
			{ "ssao async0 bloom async0", { u8"r.SSAO.Async 0", u8"r.Bloom.Async 0", nullptr } },
			{ "ssao async1 bloom async0", { u8"r.SSAO.Async 1", u8"r.Bloom.Async 0", nullptr } },
			{ "ssao async0 bloom async1", { u8"r.SSAO.Async 0", u8"r.Bloom.Async 1", nullptr } },
			{ "ssao async1 bloom async1", { u8"r.SSAO.Async 1", u8"r.Bloom.Async 1", nullptr } },
		};
		RunAsyncComputeBenchmark(configs, std::size(configs), 1);
	}

	/**
	* VisBuffer コンピュートリゾルブの async(r.VisBuffer.ResolveAsync)。重ねる相手 = シャドウのラスタ(ShadowNode は
	* G-Buffer 直後)。マテリアル数を模して 24 バケットへ振り分ける(分類 + バケット毎 DispatchIndirect の実コストを見る)。
	*/
	TEST(AsyncComputeBenchmark, DISABLED_VisBufferResolveAsyncOnOffInterleaved)
	{
		const BenchConfig configs[]{
			{ "resolve async0", { u8"r.VisBuffer.ResolveAsync 0", nullptr } },
			{ "resolve async1", { u8"r.VisBuffer.ResolveAsync 1", nullptr } },
		};
		RunAsyncComputeBenchmark(configs, std::size(configs), 24);
	}
}
