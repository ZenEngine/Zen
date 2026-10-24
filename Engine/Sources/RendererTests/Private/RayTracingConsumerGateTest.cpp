#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

// RT の消費者ゲート(Docs/Design/RayTracing.md §1.1)を実パイプラインで確かめる。
//  - 読み手(RT 反射・パストレーサ・GI プローブのベイク / 動的更新・DebugView の RT 表示)が無いフレームは TLAS のビルドパスも
//    面の焼きのパスも積まない(IsReady = false)。読み手の CVar を入れたフレームから作る。DebugView は次のフレームから(latch)。
//  - 需要の無いフレームが続いても BLAS の回収は進む(猶予の後に消える)。再開のフレームでまとめて作り直す。
//  - 閉じていた後に開けた RT 反射 / パストレーサの画は、ゲート無効(毎フレーム作る従来の挙動)と一致する。
namespace zen::test
{
	namespace
	{
		constexpr const char* kBuildPassName{ "RayTracingSceneBuild" };
		constexpr const char* kSurfaceBakePassName{ "RtSurfaceBake" };
		constexpr const char* kProbeBakePassName{ "ProbeVolumeBake" };

		[[nodiscard]] bool HasPass(const RenderGraphDebugSnapshot& snapshot, const char* name)
		{
			for (const RenderGraphDebugSnapshot::Pass& pass : snapshot.passes)
			{
				if (std::strcmp(reinterpret_cast<const char*>(pass.name.data()), name) == 0)
				{
					return true;
				}
			}
			return false;
		}

		/** Passes/RtSurfaceBakeTest.slang の RtSurfaceBakeTestParams と同じ先頭 16B(残りは既定マテリアルの粗さ・金属・テクスチャ)。 */
		struct GlowBlock final
		{
			float tint[3]{ 1.0f, 1.0f, 1.0f };
			float emissiveScale{ 0.0f };
			float roughness{ 1.0f };
			float metallic{ 0.0f };
			uint32_t albedoTexture{ 0xFFFFFFFFu };
			uint32_t normalTexture{ 0xFFFFFFFFu };
		};
		static_assert(sizeof(GlowBlock) == sizeof(GpuMaterial));

		/** 平行光(進行方向 direction。正規化はここで行う)。 */
		[[nodiscard]] DirectionalLightHandle AddSun(RenderScene& scene, const Vector3f& direction, const float intensity)
		{
			const Vector3f dir{ direction.NormalizedOr(Vector3f{ 0.0f, -1.0f, 0.0f }) };
			GpuDirectionalLight sun{};
			sun.intensity = intensity;
			sun.direction[0] = dir.GetX();
			sun.direction[1] = dir.GetY();
			sun.direction[2] = dir.GetZ();
			return scene.GetDirectionalLightFeature().AcquireLight(sun, true);
		}

		/** 1 フレーム描いて、そのフレームのグラフのコンパイル結果を返す。 */
		[[nodiscard]] RenderGraphDebugSnapshot RunFrame(RenderSystem& system, RenderScene& scene, RenderGraphResourcePool& pool,
			const PipelineCaptureDesc& view, uint64_t& frameCounter)
		{
			RenderGraphDebugSnapshot snapshot{};
			(void)CapturePipelineFrames(system, scene, pool, view, 1, frameCounter, &snapshot);
			return snapshot;
		}

		/** 画素ごとの差(BGRA8)。max = 全画素・全チャンネルの最大、mean = 平均。 */
		struct ImageDiff final
		{
			uint32_t max{ 0 };
			double mean{ 0.0 };
		};

		[[nodiscard]] ImageDiff Diff(const PipelineCapture& a, const PipelineCapture& b)
		{
			ImageDiff diff{};
			if (a.bgra.size() != b.bgra.size() || a.bgra.empty())
			{
				diff.max = 255;
				diff.mean = 255.0;
				return diff;
			}
			uint64_t sum{ 0 };
			for (size_t i{ 0 }; i < a.bgra.size(); ++i)
			{
				const uint32_t d{ static_cast<uint32_t>(std::abs(static_cast<int32_t>(a.bgra[i]) - static_cast<int32_t>(b.bgra[i]))) };
				diff.max = (std::max)(diff.max, d);
				sum += d;
			}
			diff.mean = static_cast<double>(sum) / static_cast<double>(a.bgra.size());
			return diff;
		}

		/** 鏡の床(上面 y = 0)+ カメラの視錐台の外の赤い壁(ReflectionsTest と同じ。床に映る赤は RT の経路の寄与だけ)。 */
		void AddMirrorFloorAndHiddenWall(GiBoxScene& boxes)
		{
			boxes.AddBox(Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 40.0f, 1.0f, 40.0f }, 0.9f, 0.9f, 0.9f,
				/*roughness=*/0.0f, /*metallic=*/1.0f);
			boxes.AddBox(Vector3f{ 0.0f, 20.0f, -2.5f }, Vector3f{ 40.0f, 40.0f, 1.0f }, 0.8f, 0.05f, 0.05f);
		}

		/** カメラ (0, 1, 4) から -Z へ向き、下へ 55° 傾けて床だけを見る。 */
		[[nodiscard]] PipelineCaptureDesc MakeFloorView(const PostProcessSnapshot& postProcess, const uint32_t viewId = 1)
		{
			return MakeGiView(Vector3f{ 0.0f, 1.0f, 4.0f }, Quaternion::FromRotationX(-Math::Pi * 55.0f / 180.0f),
				Math::Pi * 40.0f / 180.0f, postProcess, viewId);
		}

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateRayTracingDevice()
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
				rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			if (device != nullptr && !device->SupportsRayTracing())
			{
				device.reset();
			}
			return device;
		}

		/** 面を焼く発光マテリアル(Passes/RtSurfaceBakeTest.slang の CsRtSurfaceBakeGlowTest。焼くまでは RT で発光 0)の結線。 */
		[[nodiscard]] MeshMaterialBinding MakeGlowBinding(RenderSystem& system, RenderScene& scene, MaterialShaderCache& shaderCache,
			const GlowBlock& glow)
		{
			MeshMaterialBinding binding{};
			binding.pipeline = shaderCache.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = shaderCache.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.rtDefaultMaterialLayout = true;
			binding.paramOffset = scene.GetMaterialSystem().RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&glow), sizeof(glow) });
			binding.rtSurfaceBakePipeline = shaderCache.GetOrCreate("rt-surface-bake-glow-gate-test",
				system.GetShaderLibrary().GetBytecode("Passes.RtSurfaceBakeTest", "CsRtSurfaceBakeGlowTest"), MaterialVertexPath::SurfaceBake);
			return binding;
		}
	}

	// 読み手ごとの開閉・DebugView の latch・需要の無いフレームの BLAS の回収・面の焼きを積まないこと。
	TEST(RayTracingConsumerGate, OpensOnlyForConsumers)
	{
		std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
		if (!device)
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.RayTracing.ConsumerGate", u8"1"));
			ASSERT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.RtSurfaceBake", u8"1"));

			GiBoxScene boxes{ system, scene };
			AddMirrorFloorAndHiddenWall(boxes);

			// 面を焼くマテリアルの箱(焼きのパスが積まれるかを見る)。
			MaterialShaderCache shaderCache{ system.GetDevice(), system.GetShaderLibrary() };
			const GlowBlock glow{ .tint = { 1.0f, 0.6f, 0.3f }, .emissiveScale = 1.0f };
			MeshMaterialBinding binding{};
			binding.pipeline = shaderCache.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = shaderCache.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.rtDefaultMaterialLayout = true;
			binding.paramOffset = scene.GetMaterialSystem().RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&glow), sizeof(glow) });
			binding.rtSurfaceBakePipeline = shaderCache.GetOrCreate("rt-surface-bake-glow-gate",
				system.GetShaderLibrary().GetBytecode("Passes.RtSurfaceBakeTest", "CsRtSurfaceBakeGlowTest"), MaterialVertexPath::SurfaceBake);
			ASSERT_TRUE(binding.rtSurfaceBakePipeline.IsValid());
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource glowBox{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"GateGlowBox") };
			const MeshHandle glowHandle{ scene.GetMeshFeature().AcquireMesh(glowBox, { binding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 3.0f, 0.5f, -6.0f })) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			const PipelineCaptureDesc view{ MakeFloorView(postProcess) };
			uint64_t frameCounter{ 0 };

			// ---- 読み手なし: TLAS も面の焼きも作らない。 ----
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_FALSE(rayTracing.LastDemand().Any()) << "frame " << i;
				EXPECT_FALSE(rayTracing.IsReady()) << "frame " << i << ": 読み手が無いのに TLAS を作った";
				EXPECT_FALSE(HasPass(snapshot, kBuildPassName)) << "frame " << i << ": 読み手が無いのに RayTracingSceneBuild が積まれた";
				EXPECT_FALSE(HasPass(snapshot, kSurfaceBakePassName)) << "frame " << i << ": 読み手が無いのに面の焼きが積まれた";
			}
			EXPECT_EQ(system.GetRtSurfaceBakeCache().BakeCount(binding.paramOffset), 0u) << "読み手が無いのに面を焼いた";
			EXPECT_EQ(rayTracing.BlasCount(), 0u) << "読み手が無いのに BLAS を作った";

			// ---- ゲート無効(従来どおり毎フレーム): 作る。焼きも進む。 ----
			{
				ScopedCVars gateOff{};
				ASSERT_TRUE(gateOff.Set(u8"r.RayTracing.ConsumerGate", u8"0"));
				const RenderGraphDebugSnapshot first{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_TRUE(rayTracing.LastDemand().gateDisabled);
				EXPECT_TRUE(rayTracing.IsReady());
				EXPECT_TRUE(HasPass(first, kBuildPassName));
				EXPECT_TRUE(HasPass(first, kSurfaceBakePassName)) << "焼いていない面を要求したフレームに焼きのパスが無い";
				(void)RunFrame(system, scene, pool, view, frameCounter);
				EXPECT_GT(system.GetRtSurfaceBakeCache().BakeCount(binding.paramOffset), 0u);
				EXPECT_GT(rayTracing.BlasCount(), 0u);
			}

			// ---- 需要の無いフレームが猶予ぶん続くと、このシーンだけが使っていた BLAS は回収される(回収は止めない)。 ----
			for (uint64_t i{ 0 }; i <= RenderMeshSystem::kBlasRetireTicks; ++i)
			{
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_FALSE(rayTracing.IsReady());
				EXPECT_FALSE(HasPass(snapshot, kBuildPassName));
			}
			EXPECT_EQ(rayTracing.BlasCount(), 0u) << "需要の無いフレームで BLAS の回収が進んでいない";

			// ---- グローバル CVar の読み手は、入れたフレームから作る(BLAS もこのフレームでまとめて作り直す)。 ----
			const auto expectOpensNow = [&](const char8_t* name, const char8_t* value, const auto& demandField)
			{
				ScopedCVars consumer{};
				ASSERT_TRUE(consumer.Set(name, value));
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_TRUE(demandField(rayTracing.LastDemand())) << reinterpret_cast<const char*>(name);
				EXPECT_TRUE(rayTracing.IsReady()) << reinterpret_cast<const char*>(name) << ": 入れたフレームに TLAS が無い";
				EXPECT_TRUE(HasPass(snapshot, kBuildPassName)) << reinterpret_cast<const char*>(name);
				EXPECT_GT(rayTracing.BlasCount(), 0u) << reinterpret_cast<const char*>(name) << ": BLAS を作り直していない";
			};
			expectOpensNow(u8"r.Reflections.Mode", u8"3", [](const RayTracingScene::Demand& d) { return d.reflections; });
			expectOpensNow(u8"r.PathTracer", u8"1", [](const RayTracingScene::Demand& d) { return d.pathTracer; });
			// 抜いたフレームから閉じる。
			{
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_FALSE(rayTracing.LastDemand().Any());
				EXPECT_FALSE(rayTracing.IsReady());
				EXPECT_FALSE(HasPass(snapshot, kBuildPassName));
			}

			// ---- DebugView の RT 表示: view の BuildGraph で初めて分かる = 次のフレームから作る(latch)。 ----
			{
				PipelineCaptureDesc rtView{ view };
				rtView.viewMode = ViewMode::RtInstance;
				const RenderGraphDebugSnapshot first{ RunFrame(system, scene, pool, rtView, frameCounter) };
				EXPECT_FALSE(rayTracing.LastDemand().viewLatch) << "切り替えた最初のフレームはまだ需要が届いていない";
				EXPECT_FALSE(HasPass(first, kBuildPassName));
				const RenderGraphDebugSnapshot second{ RunFrame(system, scene, pool, rtView, frameCounter) };
				EXPECT_TRUE(rayTracing.LastDemand().viewLatch);
				EXPECT_TRUE(rayTracing.IsReady()) << "DebugView の RT 表示の 2 フレーム目に TLAS が無い";
				EXPECT_TRUE(HasPass(second, kBuildPassName));
				// 戻した次のフレームは前のフレームの需要が残る(1 フレームだけ)。その次で閉じる。
				const RenderGraphDebugSnapshot back{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_TRUE(rayTracing.LastDemand().viewLatch);
				const RenderGraphDebugSnapshot closed{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_FALSE(rayTracing.LastDemand().Any());
				EXPECT_FALSE(HasPass(closed, kBuildPassName));
			}

			// ---- GI の動的更新: 要求のフレームから作り、同じフレームに動的更新を始める。CVar を戻したら閉じる。 ----
			{
				ScopedCVars dynamic{};
				ASSERT_TRUE(dynamic.Set(u8"r.GI.Dynamic", u8"1"));
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_TRUE(rayTracing.LastDemand().giVolume);
				EXPECT_TRUE(rayTracing.IsReady());
				EXPECT_TRUE(HasPass(snapshot, kBuildPassName));
				EXPECT_TRUE(scene.GetGiProbeVolume().IsDynamic()) << "動的更新が要求のフレームに始まらない(TLAS がその判定より後になった)";
			}
			{
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_FALSE(scene.GetGiProbeVolume().IsDynamic());
				EXPECT_FALSE(rayTracing.LastDemand().Any());
				EXPECT_FALSE(HasPass(snapshot, kBuildPassName));
			}

			// ---- GI の静的ベイク: 要求のフレームから終わるまで作り、終わったら閉じる。 ----
			{
				(void)ConsoleRegistry::Get().Execute(u8"gi.bakevolume 1");
				const RenderGraphDebugSnapshot snapshot{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_TRUE(rayTracing.LastDemand().giVolume);
				EXPECT_TRUE(rayTracing.IsReady());
				EXPECT_TRUE(HasPass(snapshot, kBuildPassName));
				const GiProbeVolume& probes{ scene.GetGiProbeVolume() };
				ASSERT_TRUE(probes.HasPendingVolumeWork()) << "ベイクが始まらない";
				uint32_t frames{ 1 };
				while (probes.HasPendingVolumeWork() && frames < 4000)
				{
					(void)RunFrame(system, scene, pool, view, frameCounter);
					EXPECT_TRUE(rayTracing.IsReady()) << "ベイクの進行中に TLAS が無い(frame " << frames << ")";
					++frames;
				}
				ASSERT_FALSE(probes.HasPendingVolumeWork()) << "ベイクが終わらない";
				const RenderGraphDebugSnapshot after{ RunFrame(system, scene, pool, view, frameCounter) };
				EXPECT_FALSE(rayTracing.LastDemand().Any()) << "ベイクが終わった後も開いたまま";
				EXPECT_FALSE(HasPass(after, kBuildPassName));
				std::printf("[rt gate] 静的ベイク %u フレーム\n", frames);
			}

			scene.GetMeshFeature().ReleaseMesh(glowHandle);
			boxes.Release();
			glowBox.Destroy(system.GetDevice());
		}
	}

	// 閉じていた間に焼いていない面があると、静的 GI ベイクはその面が焼けるまで進まない(ベイクの要求で開いた最初のフレームは
	// 面が未焼き = 解析の値。進めると、そのフレームのプローブが発光の無い値で焼かれる)。
	TEST(RayTracingConsumerGate, StaticBakeWaitsForSurfaceBake)
	{
		std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
		if (!device)
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.RayTracing.ConsumerGate", u8"1"));
			ASSERT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.RtSurfaceBake", u8"1"));

			GiBoxScene boxes{ system, scene };
			AddPartitionRoom(boxes, 0.6f, false, PartitionKind::None);

			MaterialShaderCache shaderCache{ system.GetDevice(), system.GetShaderLibrary() };
			const GlowBlock glow{ .tint = { 1.0f, 0.6f, 0.3f }, .emissiveScale = 20.0f };
			MeshMaterialBinding binding{};
			binding.pipeline = shaderCache.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = shaderCache.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.rtDefaultMaterialLayout = true;
			binding.paramOffset = scene.GetMaterialSystem().RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&glow), sizeof(glow) });
			binding.rtSurfaceBakePipeline = shaderCache.GetOrCreate("rt-surface-bake-glow-hold",
				system.GetShaderLibrary().GetBytecode("Passes.RtSurfaceBakeTest", "CsRtSurfaceBakeGlowTest"), MaterialVertexPath::SurfaceBake);
			ASSERT_TRUE(binding.rtSurfaceBakePipeline.IsValid());
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource glowBox{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"HoldGlowBox") };
			const MeshHandle glowHandle{ scene.GetMeshFeature().AcquireMesh(glowBox, { binding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -1.5f, 0.5f, 0.0f })) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			const PipelineCaptureDesc view{ MakePartitionReceiverView(postProcess) };
			uint64_t frameCounter{ 0 };
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				(void)RunFrame(system, scene, pool, view, frameCounter);
			}
			ASSERT_EQ(system.GetRtSurfaceBakeCache().BakeCount(binding.paramOffset), 0u) << "前提: 読み手が無い間は面を焼かない";

			(void)ConsoleRegistry::Get().Execute(u8"gi.bakevolume 1");
			const RenderGraphDebugSnapshot first{ RunFrame(system, scene, pool, view, frameCounter) };
			ASSERT_TRUE(scene.GetGiProbeVolume().HasPendingVolumeWork()) << "ベイクが始まらない";
			EXPECT_TRUE(rayTracing.IsReady());
			EXPECT_GT(rayTracing.LastStats().unbakedSurfaceCount, 0u) << "前提: 開けた最初のフレームは面が未焼き";
			EXPECT_TRUE(HasPass(first, kSurfaceBakePassName)) << "開けた最初のフレームに面の焼きが積まれていない";
			EXPECT_FALSE(HasPass(first, kProbeBakePassName)) << "面が未焼きのフレームに静的ベイクを進めた";

			const RenderGraphDebugSnapshot second{ RunFrame(system, scene, pool, view, frameCounter) };
			EXPECT_EQ(rayTracing.LastStats().unbakedSurfaceCount, 0u) << "焼いた次のフレームも未焼きが残る";
			EXPECT_TRUE(rayTracing.SurfaceBakeSettled());
			EXPECT_TRUE(HasPass(second, kProbeBakePassName)) << "面が焼けた後も静的ベイクが進まない";

			scene.GetMeshFeature().ReleaseMesh(glowHandle);
			boxes.Release();
			glowBox.Destroy(system.GetDevice());
		}
	}

	// 閉じていた後に開けた RT 反射 / パストレーサの画が、ゲート無効(毎フレーム作る従来の挙動)と一致する。
	TEST(RayTracingConsumerGate, ReopenedFramesMatchAlwaysBuilt)
	{
		struct Run final
		{
			std::vector<PipelineCapture> reflections{};
			std::vector<PipelineCapture> pathTracer{};
			bool reflectionsReadyAtFirstFrame{ false };
			bool pathTracerReadyAtFirstFrame{ false };
			size_t blasAfterIdle{ 0 };
		};
		constexpr uint32_t kIdleFrames{ 12 }; // > kBlasRetireTicks = ゲートありでは BLAS が回収されてから開ける
		static_assert(kIdleFrames > RenderMeshSystem::kBlasRetireTicks);

		const auto runSequence = [&](const char8_t* gate, Run& out) -> bool
		{
			std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
			if (!device)
			{
				return false;
			}
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			EXPECT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RayTracing.ConsumerGate", gate));
			EXPECT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));

			GiBoxScene boxes{ system, scene };
			AddMirrorFloorAndHiddenWall(boxes);
			const DirectionalLightHandle sun{ AddSun(scene, Vector3f{ 0.0f, -0.4f, -1.0f }, 4.0f) };
			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			uint64_t frameCounter{ 0 };

			// 読み手の無いフレーム(ゲートありは TLAS を作らず、BLAS も猶予の後に回収される)。
			const PipelineCaptureDesc idleView{ MakeFloorView(postProcess, 1) };
			for (uint32_t i{ 0 }; i < kIdleFrames; ++i)
			{
				(void)CapturePipelineFrames(system, scene, pool, idleView, 1, frameCounter);
			}
			out.blasAfterIdle = rayTracing.BlasCount();

			// RT 反射を入れる(新しい view = SSR の履歴の差を持ち込まない)。
			{
				ScopedCVars mode{};
				EXPECT_TRUE(mode.Set(u8"r.Reflections.Mode", u8"3"));
				const PipelineCaptureDesc reflectionView{ MakeFloorView(postProcess, 2) };
				for (uint32_t i{ 0 }; i < 2; ++i)
				{
					out.reflections.push_back(CapturePipelineFrames(system, scene, pool, reflectionView, 1, frameCounter));
					if (i == 0)
					{
						out.reflectionsReadyAtFirstFrame = rayTracing.IsReady();
					}
				}
			}
			// パストレーサへ切り替える(新しい view = 蓄積は 0 から)。
			{
				ScopedCVars pathTracer{};
				EXPECT_TRUE(pathTracer.Set(u8"r.PathTracer", u8"1"));
				const PipelineCaptureDesc pathTracerView{ MakeFloorView(postProcess, 3) };
				for (uint32_t i{ 0 }; i < 3; ++i)
				{
					out.pathTracer.push_back(CapturePipelineFrames(system, scene, pool, pathTracerView, 1, frameCounter));
					if (i == 0)
					{
						out.pathTracerReadyAtFirstFrame = rayTracing.IsReady();
					}
				}
			}

			scene.GetDirectionalLightFeature().ReleaseLight(sun);
			boxes.Release();
			return true;
		};

		Run alwaysBuilt{};
		if (!runSequence(u8"0", alwaysBuilt))
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		Run gated{};
		ASSERT_TRUE(runSequence(u8"1", gated));

		EXPECT_GT(alwaysBuilt.blasAfterIdle, 0u) << "前提: ゲート無効では読み手が無くても BLAS がある";
		EXPECT_EQ(gated.blasAfterIdle, 0u) << "前提: ゲートありでは読み手の無いフレームが猶予を超えて BLAS が回収済み";
		EXPECT_TRUE(gated.reflectionsReadyAtFirstFrame) << "RT 反射を入れたフレームに TLAS が無い";
		EXPECT_TRUE(gated.pathTracerReadyAtFirstFrame) << "パストレーサを入れたフレームに TLAS が無い";

		// RT の経路が実際に描いた(両方が縮退して一致したのではない): 床に画面外の赤い壁が映る。
		const LinearMean reflected{ MeanLinearRgb(gated.reflections.back()) };
		std::printf("[rt gate] ゲートありの RT 反射 2 フレーム目 RGB = (%.5f, %.5f, %.5f)\n", reflected.r, reflected.g, reflected.b);
		EXPECT_GT(reflected.r, 0.02) << "RT 反射の床が暗い";
		EXPECT_GT(reflected.r / (reflected.g + 1.0e-4), 3.0) << "床に壁の赤が映っていない";

		ASSERT_EQ(gated.reflections.size(), alwaysBuilt.reflections.size());
		for (size_t i{ 0 }; i < gated.reflections.size(); ++i)
		{
			const ImageDiff diff{ Diff(gated.reflections[i], alwaysBuilt.reflections[i]) };
			std::printf("[rt gate] RT 反射 %zu フレーム目: 最大差 %u / 平均差 %.4f\n", i + 1, diff.max, diff.mean);
			EXPECT_LE(diff.max, 2u) << "RT 反射 " << (i + 1) << " フレーム目がゲート無効と一致しない";
			EXPECT_LT(diff.mean, 0.05) << "RT 反射 " << (i + 1) << " フレーム目";
		}
		const LinearMean traced{ MeanLinearRgb(gated.pathTracer.back()) };
		std::printf("[rt gate] ゲートありのパストレーサ 3 フレーム目 RGB = (%.5f, %.5f, %.5f)\n", traced.r, traced.g, traced.b);
		EXPECT_GT(traced.Rgb(), 0.001) << "パストレーサの画が黒い(描いていない)";
		ASSERT_EQ(gated.pathTracer.size(), alwaysBuilt.pathTracer.size());
		for (size_t i{ 0 }; i < gated.pathTracer.size(); ++i)
		{
			const ImageDiff diff{ Diff(gated.pathTracer[i], alwaysBuilt.pathTracer[i]) };
			std::printf("[rt gate] パストレーサ %zu フレーム目: 最大差 %u / 平均差 %.4f\n", i + 1, diff.max, diff.mean);
			EXPECT_LE(diff.max, 2u) << "パストレーサ " << (i + 1) << " フレーム目がゲート無効と一致しない";
			EXPECT_LT(diff.mean, 0.05) << "パストレーサ " << (i + 1) << " フレーム目";
		}
	}

	// 閉じている間にブロックが書き換わった(焼いたことのある)面は、開けたフレームに焼き直しの上限を超えた分が古い焼きのまま残る。
	// 静的 GI ベイクはその焼き直しが追いつくまで進めない(未焼きの面だけを待つと、古い焼きで撃ったプローブが残る)。
	TEST(RayTracingConsumerGate, StaticBakeWaitsForStaleSurfaceRebake)
	{
		std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
		if (!device)
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };
			RtSurfaceBakeCache& bakeCache{ system.GetRtSurfaceBakeCache() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.RayTracing.ConsumerGate", u8"1"));
			ASSERT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.RtSurfaceBake", u8"1"));
			ASSERT_TRUE(cvars.Set(u8"r.RtSurfaceBake.MaxPerFrame", u8"1")); // 2 個の焼き直しが 1 フレームに収まらない

			GiBoxScene boxes{ system, scene };
			AddPartitionRoom(boxes, 0.6f, false, PartitionKind::None);

			MaterialShaderCache shaderCache{ system.GetDevice(), system.GetShaderLibrary() };
			GlowBlock glowA{ .tint = { 1.0f, 0.6f, 0.3f }, .emissiveScale = 20.0f };
			GlowBlock glowB{ .tint = { 0.3f, 0.6f, 1.0f }, .emissiveScale = 20.0f };
			const MeshMaterialBinding bindingA{ MakeGlowBinding(system, scene, shaderCache, glowA) };
			const MeshMaterialBinding bindingB{ MakeGlowBinding(system, scene, shaderCache, glowB) };
			ASSERT_TRUE(bindingA.rtSurfaceBakePipeline.IsValid());
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource glowBox{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"StaleGlowBox") };
			const MeshHandle handleA{ scene.GetMeshFeature().AcquireMesh(glowBox, { bindingA },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -1.5f, 0.5f, 1.0f })) };
			const MeshHandle handleB{ scene.GetMeshFeature().AcquireMesh(glowBox, { bindingB },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -1.5f, 0.5f, -1.0f })) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			const PipelineCaptureDesc view{ MakePartitionReceiverView(postProcess) };
			uint64_t frameCounter{ 0 };

			// 読み手を入れて両方を焼く(上限 1 = 1 フレームに 1 個)。
			{
				ScopedCVars gateOff{};
				ASSERT_TRUE(gateOff.Set(u8"r.RayTracing.ConsumerGate", u8"0"));
				for (uint32_t i{ 0 }; i < 3; ++i)
				{
					(void)RunFrame(system, scene, pool, view, frameCounter);
				}
			}
			const uint32_t bakesA{ bakeCache.BakeCount(bindingA.paramOffset) };
			const uint32_t bakesB{ bakeCache.BakeCount(bindingB.paramOffset) };
			ASSERT_GT(bakesA, 0u) << "前提: 開いている間に焼けていない";
			ASSERT_GT(bakesB, 0u) << "前提: 開いている間に焼けていない";

			// 閉じる。閉じている間に両方のブロックを書き換える(Dynamic Material Instance の値の変更など)。焼き直しは開けるまで起きない。
			(void)RunFrame(system, scene, pool, view, frameCounter);
			ASSERT_FALSE(rayTracing.IsReady()) << "前提: 読み手が無いのに開いている";
			glowA.emissiveScale = 5.0f;
			glowB.emissiveScale = 5.0f;
			ASSERT_TRUE(scene.GetMaterialSystem().UpdateBlock(bindingA.paramOffset,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&glowA), sizeof(glowA) }));
			ASSERT_TRUE(scene.GetMaterialSystem().UpdateBlock(bindingB.paramOffset,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&glowB), sizeof(glowB) }));
			for (uint32_t i{ 0 }; i < 2; ++i)
			{
				(void)RunFrame(system, scene, pool, view, frameCounter); // 書き換えを GPU へ写す(閉じたまま)
			}
			ASSERT_EQ(bakeCache.BakeCount(bindingA.paramOffset), bakesA) << "前提: 閉じている間に焼き直した";

			(void)ConsoleRegistry::Get().Execute(u8"gi.bakevolume 1");
			const RenderGraphDebugSnapshot first{ RunFrame(system, scene, pool, view, frameCounter) };
			ASSERT_TRUE(scene.GetGiProbeVolume().HasPendingVolumeWork()) << "ベイクが始まらない";
			EXPECT_TRUE(rayTracing.IsReady());
			EXPECT_EQ(rayTracing.LastStats().unbakedSurfaceCount, 0u) << "前提: 未焼きの面は無い(焼き直し待ちだけ)";
			EXPECT_EQ(rayTracing.LastStats().staleSurfaceCount, 1u) << "上限 1 で 2 個の焼き直しのうち 1 個は次へ回るはず";
			EXPECT_TRUE(rayTracing.SurfacesPending());
			EXPECT_TRUE(HasPass(first, kSurfaceBakePassName)) << "開けた最初のフレームに焼き直しが積まれていない";
			EXPECT_FALSE(HasPass(first, kProbeBakePassName)) << "古い焼きの面が残るフレームに静的ベイクを進めた";

			const RenderGraphDebugSnapshot second{ RunFrame(system, scene, pool, view, frameCounter) };
			EXPECT_EQ(rayTracing.LastStats().staleSurfaceCount, 0u) << "焼き直しが追いつかない";
			EXPECT_FALSE(rayTracing.SurfacesPending());
			EXPECT_TRUE(rayTracing.SurfaceBakeSettled());
			EXPECT_TRUE(HasPass(second, kProbeBakePassName)) << "焼き直しが済んだ後も静的ベイクが進まない";
			EXPECT_GT(bakeCache.BakeCount(bindingA.paramOffset), bakesA) << "A を焼き直していない";
			EXPECT_GT(bakeCache.BakeCount(bindingB.paramOffset), bakesB) << "B を焼き直していない";

			scene.GetMeshFeature().ReleaseMesh(handleA);
			scene.GetMeshFeature().ReleaseMesh(handleB);
			boxes.Release();
			glowBox.Destroy(system.GetDevice());
		}
	}

	// 閉じていた RT シーンをパストレーサで開けると、最初のフレームは面が未焼き(この材質は RT で発光 0)。その暫定のフレームを蓄積に
	// 残さない = 面が焼けてからの蓄積が、ゲート無効(開ける前から焼けていた)の蓄積とサンプル数ごとに一致する。
	TEST(RayTracingConsumerGate, PathTracerDiscardsProvisionalFrames)
	{
		struct Run final
		{
			std::vector<PipelineCapture> settled{}; // 面が焼けた後(暫定でない)のフレーム
			uint32_t provisionalFrames{ 0 };        // パストレーサを入れてから面が焼けるまでのフレーム
		};
		constexpr uint32_t kSettledFrames{ 3 };
		constexpr uint32_t kMaxFrames{ 12 };

		const auto runSequence = [&](const char8_t* gate, Run& out) -> bool
		{
			std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
			if (!device)
			{
				return false;
			}
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			EXPECT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RayTracing.ConsumerGate", gate));
			EXPECT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RtSurfaceBake", u8"1"));

			GiBoxScene boxes{ system, scene };
			AddMirrorFloorAndHiddenWall(boxes);
			MaterialShaderCache shaderCache{ system.GetDevice(), system.GetShaderLibrary() };
			const GlowBlock glow{ .tint = { 1.0f, 0.6f, 0.3f }, .emissiveScale = 1.0f };
			const MeshMaterialBinding binding{ MakeGlowBinding(system, scene, shaderCache, glow) };
			EXPECT_TRUE(binding.rtSurfaceBakePipeline.IsValid());
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource glowBox{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"PtGlowBox") };
			const MeshHandle glowHandle{ scene.GetMeshFeature().AcquireMesh(glowBox, { binding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.5f, 0.0f })) };

			// 発光 1 の箱を正面に見る(空・太陽なし = 画の明るさは箱の発光だけ)。
			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			uint64_t frameCounter{ 0 };
			const PipelineCaptureDesc idleView{ MakeGiView(Vector3f{ 0.0f, 0.5f, 3.0f }, Quaternion::Identity,
				Math::Pi * 40.0f / 180.0f, postProcess, 1) };
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				(void)CapturePipelineFrames(system, scene, pool, idleView, 1, frameCounter);
			}

			// パストレーサを入れる(新しい view = 蓄積は 0 から)。
			{
				ScopedCVars pathTracer{};
				EXPECT_TRUE(pathTracer.Set(u8"r.PathTracer", u8"1"));
				const PipelineCaptureDesc pathTracerView{ MakeGiView(Vector3f{ 0.0f, 0.5f, 3.0f }, Quaternion::Identity,
					Math::Pi * 40.0f / 180.0f, postProcess, 2) };
				for (uint32_t i{ 0 }; i < kMaxFrames && out.settled.size() < kSettledFrames; ++i)
				{
					PipelineCapture capture{ CapturePipelineFrames(system, scene, pool, pathTracerView, 1, frameCounter) };
					EXPECT_TRUE(rayTracing.IsReady()) << "パストレーサを入れたのに TLAS が無い(frame " << i << ")";
					if (rayTracing.SurfacesPending())
					{
						EXPECT_TRUE(out.settled.empty()) << "焼けた後に暫定へ戻った";
						++out.provisionalFrames;
						continue;
					}
					out.settled.push_back(std::move(capture));
				}
			}

			scene.GetMeshFeature().ReleaseMesh(glowHandle);
			boxes.Release();
			glowBox.Destroy(system.GetDevice());
			return true;
		};

		Run alwaysBuilt{};
		if (!runSequence(u8"0", alwaysBuilt))
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		Run gated{};
		ASSERT_TRUE(runSequence(u8"1", gated));

		EXPECT_EQ(alwaysBuilt.provisionalFrames, 0u) << "前提: ゲート無効では入れる前に面が焼けている";
		EXPECT_GT(gated.provisionalFrames, 0u) << "前提: ゲートありでは入れた最初のフレームの面が未焼き";
		ASSERT_EQ(alwaysBuilt.settled.size(), kSettledFrames);
		ASSERT_EQ(gated.settled.size(), kSettledFrames);

		// パストレーサが箱の発光を描いた(両方が暗い画で一致したのではない)。
		const LinearMean traced{ MeanLinearRgb(gated.settled.front()) };
		std::printf("[rt gate] パストレーサ(焼けた後の 1 フレーム目) RGB = (%.5f, %.5f, %.5f) / 暫定のフレーム %u\n",
			traced.r, traced.g, traced.b, gated.provisionalFrames);
		EXPECT_GT(traced.r, 0.02) << "箱の発光が映っていない";
		EXPECT_LT(traced.Rgb(), 0.9) << "露出が飽和している(差が出ない)";

		for (size_t i{ 0 }; i < kSettledFrames; ++i)
		{
			const ImageDiff diff{ Diff(gated.settled[i], alwaysBuilt.settled[i]) };
			std::printf("[rt gate] パストレーサ 焼けた後の %zu サンプル目: 最大差 %u / 平均差 %.4f\n", i + 1, diff.max, diff.mean);
			EXPECT_LE(diff.max, 2u) << "焼けた後の " << (i + 1) << " サンプル目がゲート無効と一致しない(暫定のフレームが蓄積に残った)";
			EXPECT_LT(diff.mean, 0.05) << "焼けた後の " << (i + 1) << " サンプル目";
		}
	}

	// 焼く材質が多く、焼きの待ちの上限(kMaxSurfaceBakeWaitFrames)を超えてからパストレーサが蓄積を始めた場合も、残りが焼き上がった
	// フレームで蓄積をやり直す(SurfaceSettleSerial)= 全部焼けた後の蓄積がゲート無効と一致する。
	TEST(RayTracingConsumerGate, PathTracerRestartsWhenSurfacesLandAfterWaitLimit)
	{
		struct Run final
		{
			std::vector<PipelineCapture> settled{}; // 全部焼けた後のフレーム
			uint32_t provisionalFrames{ 0 };        // 待ちの上限の内で暫定のフレーム
			uint32_t pastLimitFrames{ 0 };          // 未焼きが残るのに上限を超えて蓄積したフレーム
		};
		constexpr uint32_t kMaterials{ RayTracingScene::kMaxSurfaceBakeWaitFrames + 2 }; // 上限 1 で焼くと上限を 2 フレーム超える
		constexpr uint32_t kSettledFrames{ 3 };
		constexpr uint32_t kMaxFrames{ kMaterials + 20 };

		const auto runSequence = [&](const char8_t* gate, const char8_t* maxPerFrame, Run& out) -> bool
		{
			std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
			if (!device)
			{
				return false;
			}
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			EXPECT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RayTracing.ConsumerGate", gate));
			EXPECT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RtSurfaceBake", u8"1"));
			EXPECT_TRUE(cvars.Set(u8"r.RtSurfaceBake.Resolution", u8"16")); // 材質が多いので焼き先を小さく
			EXPECT_TRUE(cvars.Set(u8"r.RtSurfaceBake.MaxPerFrame", maxPerFrame));

			// 発光の箱を正面の格子に並べる(材質 = ブロックは箱ごとに別。焼く順 = 要求の順)。
			MaterialShaderCache shaderCache{ system.GetDevice(), system.GetShaderLibrary() };
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource glowBox{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"LimitGlowBox") };
			std::vector<MeshHandle> handles{};
			handles.reserve(kMaterials);
			for (uint32_t i{ 0 }; i < kMaterials; ++i)
			{
				const float hue{ static_cast<float>(i % 7u) / 6.0f };
				const GlowBlock glow{ .tint = { 1.0f - 0.7f * hue, 0.3f + 0.5f * hue, 0.3f }, .emissiveScale = 1.0f };
				const MeshMaterialBinding binding{ MakeGlowBinding(system, scene, shaderCache, glow) };
				const float x{ (static_cast<float>(i % 16u) - 7.5f) * 0.4f };
				const float y{ (static_cast<float>(i / 16u) - 7.5f) * 0.4f };
				handles.push_back(scene.GetMeshFeature().AcquireMesh(glowBox, { binding },
					Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.3f, 0.3f, 0.3f }, Quaternion::Identity, Vector3f{ x, y, 0.0f })));
			}

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			uint64_t frameCounter{ 0 };
			const auto makeView = [&postProcess](const uint32_t viewId)
			{
				return MakeGiView(Vector3f{ 0.0f, 0.0f, 10.0f }, Quaternion::Identity, Math::Pi * 40.0f / 180.0f, postProcess, viewId);
			};
			const PipelineCaptureDesc idleView{ makeView(1) };
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				(void)CapturePipelineFrames(system, scene, pool, idleView, 1, frameCounter);
			}

			{
				ScopedCVars pathTracer{};
				EXPECT_TRUE(pathTracer.Set(u8"r.PathTracer", u8"1"));
				const PipelineCaptureDesc pathTracerView{ makeView(2) };
				for (uint32_t i{ 0 }; i < kMaxFrames && out.settled.size() < kSettledFrames; ++i)
				{
					PipelineCapture capture{ CapturePipelineFrames(system, scene, pool, pathTracerView, 1, frameCounter) };
					const RayTracingScene::Stats& stats{ rayTracing.LastStats() };
					if (stats.unbakedSurfaceCount + stats.staleSurfaceCount > 0)
					{
						EXPECT_TRUE(out.settled.empty()) << "全部焼けた後に未焼きへ戻った";
						if (rayTracing.SurfacesPending())
						{
							++out.provisionalFrames;
						}
						else
						{
							++out.pastLimitFrames;
						}
						continue;
					}
					out.settled.push_back(std::move(capture));
				}
			}

			for (const MeshHandle handle : handles)
			{
				scene.GetMeshFeature().ReleaseMesh(handle);
			}
			glowBox.Destroy(system.GetDevice());
			return true;
		};

		Run alwaysBuilt{};
		if (!runSequence(u8"0", u8"1024", alwaysBuilt))
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		Run gated{};
		ASSERT_TRUE(runSequence(u8"1", u8"1", gated));

		EXPECT_EQ(alwaysBuilt.provisionalFrames + alwaysBuilt.pastLimitFrames, 0u) << "前提: ゲート無効では入れる前に全部焼けている";
		EXPECT_EQ(gated.provisionalFrames, RayTracingScene::kMaxSurfaceBakeWaitFrames) << "前提: 上限までは暫定";
		EXPECT_GT(gated.pastLimitFrames, 0u) << "前提: 上限を超えて未焼きのまま蓄積したフレームがある";
		ASSERT_EQ(alwaysBuilt.settled.size(), kSettledFrames);
		ASSERT_EQ(gated.settled.size(), kSettledFrames);

		const LinearMean traced{ MeanLinearRgb(gated.settled.front()) };
		std::printf("[rt gate] 上限超え: 暫定 %u フレーム・上限超えの蓄積 %u フレーム・焼けた後 RGB = (%.5f, %.5f, %.5f)\n",
			gated.provisionalFrames, gated.pastLimitFrames, traced.r, traced.g, traced.b);
		EXPECT_GT(traced.r, 0.005) << "箱の発光が映っていない";
		for (size_t i{ 0 }; i < kSettledFrames; ++i)
		{
			const ImageDiff diff{ Diff(gated.settled[i], alwaysBuilt.settled[i]) };
			std::printf("[rt gate] 上限超え: 焼けた後の %zu サンプル目: 最大差 %u / 平均差 %.4f\n", i + 1, diff.max, diff.mean);
			EXPECT_LE(diff.max, 2u) << "焼けた後の " << (i + 1) << " サンプル目がゲート無効と一致しない(上限超えの蓄積が残った)";
			EXPECT_LT(diff.mean, 0.05) << "焼けた後の " << (i + 1) << " サンプル目";
		}
	}
}
