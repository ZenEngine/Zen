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
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include "Shadow/ShadowCascadeFit.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <cstddef>
#include <cstdio>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>
#include <ratio>
#include <vector>

// パフォーマンス切り分けベンチマーク(合否なし・数値レポートのみ)。実 cooked シーンで
// フル RenderPipeline::Render を CVar 構成別に回し、フレーム時間(CPU 記録+GPU 完了待ち)を実測する。
// 「VisBuffer が重い」系の報告を、どの機能(shadow meshlet / two-phase / occlusion / DAG cut)が
// 支配的かまで数値で特定するための常設計測。FullPipelineStabilityTest と同じ harness 構成。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		struct BenchConfig final
		{
			const char* name;
			const char8_t* commands[6]; // nullptr 終端
		};

		double Median(std::vector<double>& values)
		{
			std::sort(values.begin(), values.end());
			return values.empty() ? 0.0 : values[values.size() / 2];
		}
	}

	TEST(MeshletPerfBenchmark, CookedSceneCvarSweep)
	{
		const std::filesystem::path candidates[]{
			L"Samples/Sandbox/Intermediate/Cooked",
			L"../../../../Samples/Sandbox/Intermediate/Cooked",
		};
		std::filesystem::path cookedDir{};
		std::error_code ec{};
		for (const std::filesystem::path& candidate : candidates)
		{
			if (std::filesystem::exists(candidate, ec))
			{
				cookedDir = candidate;
				break;
			}
		}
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
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"MeshletPerfBench" } };
			scene.GetMeshFeature().SetTaskSystem(&taskSystem);

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			// エディタ実機の既定に寄せる(TAA/雲/自動露出 ON。グリッドは view 設定既定で ON)。
			// 目的は絵の検証ではなく実機で報告される「重さ」の再現なので、固定費も全部載せる。
			(void)console.Execute(u8"r.AA 1");
			(void)console.Execute(u8"r.VolumetricClouds 1");
			scene.GetVolumetricCloudsFeature().SetParameters(VolumetricCloudsParams{}); // component 相当(無いと雲は出ない)
			(void)console.Execute(u8"r.AutoExposure 1");

			GpuMaterial defaultMaterial{};
			defaultMaterial.baseColor[0] = 0.8f;
			defaultMaterial.baseColor[1] = 0.8f;
			defaultMaterial.baseColor[2] = 0.8f;
			defaultMaterial.baseColor[3] = 1.0f;
			defaultMaterial.roughness = 0.8f;
			const uint32_t paramOffset{ scene.GetMaterialSystem().RegisterBlock(Span<const std::byte>{
				reinterpret_cast<const std::byte*>(&defaultMaterial), sizeof(defaultMaterial) }) };

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			const DirectionalLightHandle sunHandle{ scene.GetDirectionalLightFeature().AcquireLight(sun, true) };

			MaterialShaderCache materialShaders{ system.GetDevice(), system.GetShaderLibrary() };
			MeshMaterialBinding binding{};
			binding.pipeline = materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = materialShaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.paramOffset = paramOffset;
			binding.rtDefaultMaterialLayout = true;

			std::vector<StaticMeshRenderResource> resources{};
			uint64_t totalMeshlets{ 0 };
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
				totalMeshlets += meshData.meshlets.size();
				boundsMin = Vector3f{ (std::min)(boundsMin.GetX(), meshData.boundsMin.GetX()),
					(std::min)(boundsMin.GetY(), meshData.boundsMin.GetY()),
					(std::min)(boundsMin.GetZ(), meshData.boundsMin.GetZ()) };
				boundsMax = Vector3f{ (std::max)(boundsMax.GetX(), meshData.boundsMax.GetX()),
					(std::max)(boundsMax.GetY(), meshData.boundsMax.GetY()),
					(std::max)(boundsMax.GetZ(), meshData.boundsMax.GetZ()) };
				resources.push_back(StaticMeshRenderResource::Create(
					system.GetDevice(), system.GetUploads(), meshData, u8"PerfBenchMesh"));
			}
			if (resources.empty())
			{
				// 積み残しコピーを送ってから抜ける(GpuUploadManager dtor の Flush 漏れ Expects 対策。
				// cooked メッシュが読めない環境=頂点レイアウト昇版直後も踏む)。
				system.GetUploads().Flush();
				GTEST_SKIP() << "meshlet 付き cooked メッシュなし";
			}
			system.GetUploads().Flush();

			std::vector<MeshHandle> handles{};
			handles.reserve(resources.size());
			for (StaticMeshRenderResource& resource : resources)
			{
				handles.push_back(scene.GetMeshFeature().AcquireMesh(resource, { binding }, Matrix44f::Identity));
			}
			std::printf("[perfbench] meshes=%zu totalMeshlets=%llu\n",
				resources.size(), static_cast<unsigned long long>(totalMeshlets));

			// シーン内部・中心付近から最長軸方向を見る(全画面をジオメトリが覆う=実機の重さを再現)。
			const Vector3f center{ (boundsMin + boundsMax) * 0.5f };
			const Vector3f extent{ (boundsMax - boundsMin) * 0.5f };
			std::printf("[perfbench] bounds=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f)\n",
				boundsMin.GetX(), boundsMin.GetY(), boundsMin.GetZ(),
				boundsMax.GetX(), boundsMax.GetY(), boundsMax.GetZ());
			const bool longX{ extent.GetX() >= extent.GetZ() };
			// 最長軸の負端寄りから正方向を見る(right/up/back は右手直交・MakeLightView 規約)。
			const Vector3f eye{ longX
				? Vector3f{ center.GetX() - extent.GetX() * 0.6f, center.GetY(), center.GetZ() }
				: Vector3f{ center.GetX(), center.GetY(), center.GetZ() - extent.GetZ() * 0.6f } };
			const Vector3f right{ longX ? Vector3f{ 0.0f, 0.0f, -1.0f } : Vector3f{ 1.0f, 0.0f, 0.0f } };
			const Vector3f up{ 0.0f, 1.0f, 0.0f };
			const Vector3f back{ longX ? Vector3f{ -1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 0.0f, -1.0f } };
			const Matrix44f worldToView{ MakeLightView(right, up, back, eye) };

			// 1 構成を回して {CPU 記録 ms 中央値, フレーム総時間 ms 中央値} を返す。
			// 毎フレーム WaitCpu で直列化する = frame 総時間 ≈ CPU 記録 + GPU 実行(重なりなしの上限)。
			// 構成間の**差分**が機能の実コスト(絶対値は重なりの無さぶん実機より大きい)。
			uint64_t frameIndex{ 1 };
			const auto measure = [&](const uint32_t width, const uint32_t height,
				const BenchConfig& config) -> std::pair<double, double>
			{
				for (const char8_t* const* cmd = config.commands; *cmd != nullptr; ++cmd)
				{
					(void)console.Execute(*cmd);
				}
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
					1.0471976f, static_cast<float>(width) / static_cast<float>(height), 0.1f) };

				constexpr uint32_t kWarmFrames{ 8 };
				constexpr uint32_t kMeasureFrames{ 32 };
				std::vector<double> recordMs{};
				std::vector<double> totalMs{};
				for (uint32_t frame = 0; frame < kWarmFrames + kMeasureFrames; ++frame)
				{
					const auto t0{ std::chrono::steady_clock::now() };
					system.GetDevice().BeginFrame();
					system.GetUploads().RetireCompleted();

					RenderView view{};
					view.SetDimensions(width, height);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(1);
					// 前置インクリメント必須: HistoryTexture::Import は「同一 frameIndex の二重 import」を
					// assert する契約(printCoverage が使った値の再利用で実際に踏んだ)。
					view.SetFrameIndex(++frameIndex);
					view.SetPrevViewProj(view.ViewProj()); // 静止カメラ

					PerViewConstants perView{};
					perView.viewProj = view.ViewProj();
					perView.invViewProj = view.ViewProj().InverseFast();
					perView.cameraWorldPos = eye;
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = 0;
					const rhi::TransientAllocation viewConstants{
						system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
					(void)system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1));
					graph.Compile();
					const rhi::SyncPoint sync{ graph.Execute() };
					const auto t1{ std::chrono::steady_clock::now() };
					system.GetDevice().WaitCpu(sync);
					const auto t2{ std::chrono::steady_clock::now() };
					system.GetDevice().EndFrame();

					if (frame >= kWarmFrames)
					{
						recordMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
						totalMs.push_back(std::chrono::duration<double, std::milli>(t2 - t0).count());
					}
				}
				return { Median(recordMs), Median(totalMs) };
			};

			const BenchConfig configs[]{
				{ "legacy               ", { u8"r.VisBuffer 0", u8"r.Shadow 1", nullptr } },
				{ "visbuffer(全既定)    ", { u8"r.VisBuffer 1", u8"r.Shadow 1", u8"r.Shadow.Meshlet 1",
					u8"r.Shadow.Meshlet.Occlusion 1", u8"r.VisBuffer.Occlusion 1", nullptr } },
				{ "vb shadowOcclusion0  ", { u8"r.Shadow.Meshlet.Occlusion 0", nullptr } },
				// GDC2026 Anvil 4 項目(2026-08-25): 受光面再投影(Occlusion 2)/ async / 両方 / async off。
				{ "vb shadowReproject   ", { u8"r.Shadow.Meshlet.Occlusion 2", u8"r.Shadow.Meshlet.Async 1", nullptr } },
				{ "vb reproject async0  ", { u8"r.Shadow.Meshlet.Occlusion 2", u8"r.Shadow.Meshlet.Async 0", nullptr } },
				{ "vb occl0 async0      ", { u8"r.Shadow.Meshlet.Occlusion 0", u8"r.Shadow.Meshlet.Async 0", nullptr } },
				{ "vb occl0 async1      ", { u8"r.Shadow.Meshlet.Occlusion 0", u8"r.Shadow.Meshlet.Async 1", nullptr } },
				{ "vb shadowMeshlet0    ", { u8"r.Shadow.Meshlet.Occlusion 1", u8"r.Shadow.Meshlet 0", nullptr } },
				{ "vb twoPhase0         ", { u8"r.Shadow.Meshlet 1", u8"r.VisBuffer.Occlusion.TwoPhase 0", nullptr } },
				{ "vb occlusion0        ", { u8"r.VisBuffer.Occlusion.TwoPhase 1", u8"r.VisBuffer.Occlusion 0", nullptr } },
				{ "vb clusterLod0       ", { u8"r.VisBuffer.Occlusion 1", u8"r.VisBuffer.ClusterLod 0", nullptr } },
				{ "vb shadow全off       ", { u8"r.VisBuffer.ClusterLod 1", u8"r.Shadow 0", nullptr } },
				{ "legacy shadow全off   ", { u8"r.VisBuffer 0", nullptr } },
			};

			// カバレッジ確認(最終画像を 1 回 readback して非ゼロ画素率を出す。カメラが壁の中などで
			// 何も見ていない計測は無意味なので、その検出)。
			const auto printCoverage = [&](const uint32_t width, const uint32_t height)
			{
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
					1.0471976f, static_cast<float>(width) / static_cast<float>(height), 0.1f) };
				const uint32_t rowPitch{ (width * 8 + 255) & ~255u };
				const uint64_t frameBytes{ static_cast<uint64_t>(rowPitch) * height };
				const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({ .sizeInBytes = frameBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"PerfBenchCoverage" }) };
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				RenderView view{};
				view.SetDimensions(width, height);
				view.SetViewTransforms(worldToView, viewToClip);
				view.SetViewId(1);
				view.SetFrameIndex(++frameIndex);
				view.SetPrevViewProj(view.ViewProj());
				PerViewConstants perView{};
				perView.viewProj = view.ViewProj();
				perView.invViewProj = view.ViewProj().InverseFast();
				perView.cameraWorldPos = eye;
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.frameIndex = 0;
				const rhi::TransientAllocation viewConstants{
					system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);
				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1)) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PerfBenchCoverage", readback,
					rhi::BufferDesc{ .sizeInBytes = frameBytes,
						.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CoverageCopyData
				{
					RGTextureSRV color{};
				};
				graph.AddComputePass<CoverageCopyData>(u8"PerfBenchCoverageCopy",
					[&](ComputePassBuilder& builder, CoverageCopyData& data)
					{
						data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, color](const RenderGraphRegistry& registry, const CoverageCopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
					});
				graph.Compile();
				system.GetDevice().WaitCpu(graph.Execute());
				system.GetDevice().EndFrame();
				const auto* pixels{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
				uint32_t nonZero{ 0 };
				for (uint32_t y = 0; y < height; ++y)
				{
					const auto* row{ reinterpret_cast<const uint16_t*>(pixels + y * rowPitch) };
					for (uint32_t x = 0; x < width; ++x)
					{
						if ((row[x * 4] | row[x * 4 + 1] | row[x * 4 + 2]) != 0) { ++nonZero; }
					}
				}
				std::printf("[perfbench] coverage=%.1f%% (%u/%u)\n",
					100.0 * nonZero / (width * height), nonZero, width * height);
				system.GetDevice().WaitIdle();
				system.GetDevice().DestroyBuffer(readback);
			};

			// ---- パス別 GPU 時間の内訳(既定構成のみ)。フレーム予算の配分を見るための表。
			//      RenderGraphProfiler がパス境界のタイムスタンプを回収する(MaxFramesInFlight 遅れ)。
			//      ウォームアップを捨て、パスごとに中央値を出す(平均だと 1 回の競合で歪む)。 ----
			// 戻り値 = (パス名→中央値 ms, GPU フレーム中央値 ms)。note が nullptr なら表を出さない
			// (交互測定の 1 反復として使う場合)。
			const auto breakdown = [&](const uint32_t width, const uint32_t height, const char* note = "")
				-> std::pair<std::map<std::string, double>, double>
			{
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
					1.0471976f, static_cast<float>(width) / static_cast<float>(height), 0.1f) };
				RenderGraphProfiler profiler{ system.GetDevice() };
				constexpr uint32_t kWarm{ 8 };
				constexpr uint32_t kFrames{ 32 };
				std::map<std::string, std::vector<double>> perPass{};
				std::vector<double> frameMs{};
				for (uint32_t frame = 0; frame < kWarm + kFrames; ++frame)
				{
					system.GetDevice().BeginFrame();
					profiler.BeginFrame();
					system.GetUploads().RetireCompleted();
					RenderView view{};
					view.SetDimensions(width, height);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(1);
					view.SetFrameIndex(++frameIndex);
					view.SetPrevViewProj(view.ViewProj());
					PerViewConstants perView{};
					perView.viewProj = view.ViewProj();
					perView.invViewProj = view.ViewProj().InverseFast();
					perView.cameraWorldPos = eye;
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = 0;
					const rhi::TransientAllocation viewConstants{
						system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);
					RenderGraph graph{ system.GetDevice(), pool, &profiler, &taskSystem };
					(void)system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view,
						system.GetOrCreateViewState(1));
					graph.Compile();
					const rhi::SyncPoint sync{ graph.Execute() };
					system.GetDevice().WaitCpu(sync);
					system.GetDevice().EndFrame();
					if (frame >= kWarm)
					{
						for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
						{
							perPass[std::string{ AsChar(timing.passName.c_str()) }].push_back(timing.milliseconds);
						}
						frameMs.push_back(profiler.GetLatestGpuFrameMs());
					}
				}
				std::vector<std::pair<double, std::string>> sorted{};
				double sum{ 0.0 };
				std::map<std::string, double> medians{};
				for (auto& [name, values] : perPass)
				{
					const double ms{ Median(values) };
					sum += ms;
					sorted.emplace_back(ms, name);
					medians.emplace(name, ms);
				}
				const double frameMedian{ Median(frameMs) };
				if (note != nullptr)
				{
					std::sort(sorted.begin(), sorted.end(),
						[](const auto& a, const auto& b) { return a.first > b.first; });
					std::printf("[perfbench] ==== パス別内訳 %ux%u %s GPU フレーム %.2fms / パス合計 %.2fms ====\n",
						width, height, note, frameMedian, sum);
					for (const auto& [ms, name] : sorted)
					{
						if (ms < 0.02) { continue; }
						std::printf("[perfbench]   %-34s %6.3f ms\n", name.c_str(), ms);
					}
				}
				return { std::move(medians), frameMedian };
			};

			// SSAO の品質段階が 1080p でどれだけ効くかを同一実行内で比べる(実行間のドリフトを避ける)。
			{
				(void)console.Execute(u8"r.VisBuffer 1");
				(void)console.Execute(u8"r.Shadow 1");
				// **交互に測る**(続けて測るとクロック変動が段階差に化ける)。段階ごとの中央値で比べる。
				const char8_t* const levels[]{ u8"r.SSAO.Quality 3", u8"r.SSAO.Quality 2", u8"r.SSAO.Quality 1" };
				const char* const names[]{ "High  ", "Medium", "Low   " };
				std::vector<double> ssao[3]{};
				std::vector<double> frame[3]{};
				for (uint32_t rep = 0; rep < 4; ++rep)
				{
					for (uint32_t level = 0; level < 3; ++level)
					{
						(void)console.Execute(levels[level]);
						const auto result{ breakdown(1920, 1080, nullptr) };
						const auto found{ result.first.find("SsaoMain") };
						ssao[level].push_back(found != result.first.end() ? found->second : 0.0);
						frame[level].push_back(result.second);
					}
				}
				for (uint32_t level = 0; level < 3; ++level)
				{
					std::sort(ssao[level].begin(), ssao[level].end());
					std::sort(frame[level].begin(), frame[level].end());
					std::printf("[perfbench] SSAO=%s 1080p  SsaoMain med %6.3f min %6.3f  GPU フレーム med %6.3f ms\n",
						names[level], Median(ssao[level]), ssao[level].front(), Median(frame[level]));
				}
				(void)console.Execute(u8"r.SSAO.Quality 2"); // 既定へ戻す
				(void)breakdown(1920, 1080, "SSAO=Medium(既定)");
			}

			const uint32_t resolutions[][2]{ { 1141, 478 }, { 3062, 1345 } };
			bool coveragePrinted{ false };
			for (const auto& res : resolutions)
			{
				std::printf("[perfbench] ---- %ux%u ----\n", res[0], res[1]);
				(void)console.Execute(u8"r.VisBuffer 1");
				(void)console.Execute(u8"r.Shadow 1");
				(void)breakdown(res[0], res[1]);
				if (!coveragePrinted)
				{
					(void)console.Execute(u8"r.VisBuffer 1");
					printCoverage(res[0], res[1]);
					coveragePrinted = true;
				}
				for (const BenchConfig& config : configs)
				{
					const auto [record, total]{ measure(res[0], res[1], config) };
					std::printf("[perfbench] %s record=%6.2fms total=%6.2fms\n", config.name, record, total);
				}
				// 次の解像度は既定構成へ戻してから(configs は前構成からの差分指定)。
				(void)console.Execute(u8"r.VisBuffer 1");
				(void)console.Execute(u8"r.Shadow 1");
			}

			scene.GetDirectionalLightFeature().ReleaseLight(sunHandle);
			for (const MeshHandle handle : handles)
			{
				scene.GetMeshFeature().ReleaseMesh(handle);
			}
			for (StaticMeshRenderResource& resource : resources)
			{
				resource.Destroy(system.GetDevice());
			}
			(void)console.Execute(u8"r.VisBuffer 0");
			system.GetDevice().WaitIdle();
		}
	}
}
