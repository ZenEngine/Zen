#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <cstdint>
#include <cstdio>
#include <memory>

// RT 反射(r.Reflections.Mode 3。Docs/Design/RayTracedReflectionsImplementationPlan.md)を実パイプラインで確かめる。
// シーン: 鏡の床(金属度 1・粗さ 0)と、カメラの視錐台の外(画面に映らない)にある赤い壁。カメラは床を見下ろすので画面は床だけ。
//   - 床の反射が壁へ届く方向へ伸びる = RT なら床に赤い壁が映る。
//   - 壁は画面に無いので、前フレームの画面色を引く SSR(モード 0)には映らない = 「画面外の物が映る」が RT の経路の寄与。
//   - モード 1(プローブだけ)でも映らない = 赤の出どころは反射の層。
// 空の環境光は切る(r.SkyLight 0)= 赤以外に床へ映るものが無い。空もプローブも無くても反射の層は合成される
// (LightingNode が環境 BRDF の LUT を渡す。渡さないと鏡面の環境光ごと 0 になり反射が捨てられていた)。
namespace zen::test
{
	namespace
	{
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

		/** カメラ (0, 1, 4) から -Z へ向き、下へ 55° 傾けて床だけを見る(画角 40° = 上端の視線も 35° 下向き = 1.43 m 先で床に当たる)。 */
		[[nodiscard]] PipelineCaptureDesc MakeFloorView(const PostProcessSnapshot& postProcess)
		{
			return MakeGiView(Vector3f{ 0.0f, 1.0f, 4.0f }, Quaternion::FromRotationX(-Math::Pi * 55.0f / 180.0f),
				Math::Pi * 40.0f / 180.0f, postProcess);
		}

		/** 鏡の床 + 画面外の赤い壁(+Z 面がカメラ側 = 太陽が正面から照らす)。 */
		void AddMirrorFloorAndHiddenWall(GiBoxScene& boxes)
		{
			boxes.AddBox(Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 40.0f, 1.0f, 40.0f }, 0.9f, 0.9f, 0.9f,
				/*roughness=*/0.0f, /*metallic=*/1.0f); // 床(上面 y = 0)
			boxes.AddBox(Vector3f{ 0.0f, 20.0f, -2.5f }, Vector3f{ 40.0f, 40.0f, 1.0f }, 0.8f, 0.05f, 0.05f); // 赤い壁(+Z 面が z = -2)
		}

		/** モード mode で frames フレーム撮った線形平均。 */
		[[nodiscard]] LinearMean CaptureMode(RenderSystem& system, RenderScene& scene, RenderGraphResourcePool& pool,
			const PipelineCaptureDesc& view, uint64_t& frameCounter, const char8_t* mode, const uint32_t frames)
		{
			ScopedCVars modeCvars{};
			EXPECT_TRUE(modeCvars.Set(u8"r.Reflections.Mode", mode));
			return MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, frames, frameCounter));
		}
	}

	TEST(Reflections, RtModeReflectsOffscreenWallThatSsrCannotSee)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		if (!device->SupportsRayTracing())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(RT 反射に DXR が要る)。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.SSR", u8"1")); // モード 0 は従来 SSR を有効にして比べる(画面外は映らないことの確認)

			GiBoxScene boxes{ system, scene };
			AddMirrorFloorAndHiddenWall(boxes);
			const DirectionalLightHandle sun{ AddSun(scene, Vector3f{ 0.0f, -0.4f, -1.0f }, 4.0f) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			const PipelineCaptureDesc view{ MakeFloorView(postProcess) };
			uint64_t frameCounter{ 0 };

			// 前提: 壁を直接見れば赤く、この露出で十分明るい(反射が暗いのか、壁がそもそも暗いのかを分ける)。
			const PipelineCaptureDesc wallView{ MakeGiView(Vector3f{ 0.0f, 3.0f, 4.0f }, Quaternion::Identity,
				Math::Pi * 40.0f / 180.0f, postProcess, 3) };
			const LinearMean wallDirect{ CaptureMode(system, scene, pool, wallView, frameCounter, u8"0", 2) };
			std::printf("[reflections] 壁を直接見た平均 RGB = (%.5f, %.5f, %.5f)\n", wallDirect.r, wallDirect.g, wallDirect.b);
			ASSERT_GT(wallDirect.r, 0.05) << "前提: 赤い壁が直接見ても暗い(露出か照明の設定が合っていない)";

			const LinearMean legacy{ CaptureMode(system, scene, pool, view, frameCounter, u8"0", 8) };
			const LinearMean probesOnly{ CaptureMode(system, scene, pool, view, frameCounter, u8"1", 8) };
			const LinearMean rt{ CaptureMode(system, scene, pool, view, frameCounter, u8"3", 8) };

			std::printf("[reflections] 鏡の床の平均 RGB: 従来 SSR = (%.5f, %.5f, %.5f) / プローブだけ = (%.5f, %.5f, %.5f) / RT = (%.5f, %.5f, %.5f)\n",
				legacy.r, legacy.g, legacy.b, probesOnly.r, probesOnly.g, probesOnly.b, rt.r, rt.g, rt.b);

			const auto redness = [](const LinearMean& mean) { return mean.r / (mean.g + 1.0e-4); };
			EXPECT_GT(rt.r, 0.02) << "RT 反射の床が暗い(画面外の赤い壁が映っていない)";
			EXPECT_GT(redness(rt), 3.0) << "床に映った色が壁の赤になっていない";
			EXPECT_LT(legacy.r, 0.005) << "前提: 画面外の壁は SSR には映らない(空も無いので床は黒)";
			EXPECT_LT(probesOnly.r, 0.005) << "前提: 反射の層を切ると壁は映らない";

			scene.GetDirectionalLightFeature().ReleaseLight(sun);
			boxes.Release();
		}
	}

	TEST(Reflections, RtModeReflectsOnTheFirstFrameWithoutColorHistory)
	{
		// SSR は前フレームの画面色を引くので、新しい view の最初のフレームには映らない。RT はヒット面をその場で照らすので映る。
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		if (!device->SupportsRayTracing())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(RT 反射に DXR が要る)。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));

			GiBoxScene boxes{ system, scene };
			AddMirrorFloorAndHiddenWall(boxes);
			const DirectionalLightHandle sun{ AddSun(scene, Vector3f{ 0.0f, -0.4f, -1.0f }, 4.0f) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			const PipelineCaptureDesc view{ MakeFloorView(postProcess) };
			uint64_t frameCounter{ 0 };
			// TLAS の構築に 1 フレーム(シーンの最初のフレームは TLAS が未準備 = 従来経路へ落ちる)。その後に新しい view を開く。
			(void)CaptureMode(system, scene, pool, view, frameCounter, u8"3", 1);
			PipelineCaptureDesc freshView{ view };
			freshView.viewId = 2;
			const LinearMean first{ CaptureMode(system, scene, pool, freshView, frameCounter, u8"3", 1) };

			std::printf("[reflections] 新しい view の 1 フレーム目 RGB = (%.5f, %.5f, %.5f)\n", first.r, first.g, first.b);
			EXPECT_GT(first.r, 0.02) << "色履歴の無い最初のフレームで RT 反射が映らない";
			EXPECT_GT(first.r / (first.g + 1.0e-4), 3.0) << "最初のフレームの床に壁の赤が映っていない";

			scene.GetDirectionalLightFeature().ReleaseLight(sun);
			boxes.Release();
		}
	}

	TEST(Reflections, EnvBrdfLutIsNotReadableInTheFrameThatBakesIt)
	{
		// 空もプローブも無いシーンで反射の層だけが LUT を使うとき、LightingNode は IsEnvBrdfLutReadyForSampling で判定する。
		// LUT は焼いたグラフの終端まで UAV なので、焼いたフレームは(同じグラフに積んだ 2 つ目以降の view も含めて)読めない。
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			SkyLightFeature& sky{ scene.GetSkyLightFeature() };
			constexpr uint64_t kFrame{ 100 };
			EXPECT_FALSE(sky.IsEnvBrdfLutReadyForSampling(kFrame)) << "焼く前は読めない";
			{
				rhi::Device& rhiDevice{ system.GetDevice() };
				rhiDevice.BeginFrame();
				RenderGraph graph{ rhiDevice, pool };
				sky.AddPasses(graph, kFrame); // 1 つ目の view: ここで焼く
				EXPECT_FALSE(sky.IsEnvBrdfLutReadyForSampling(kFrame)) << "焼いたフレームでは読めない";
				sky.AddPasses(graph, kFrame); // 同じグラフの 2 つ目の view
				EXPECT_FALSE(sky.IsEnvBrdfLutReadyForSampling(kFrame)) << "同じフレームの 2 つ目の view でも読めない(終端の SRV 遷移の前)";
				graph.Compile();
				rhiDevice.WaitCpu(graph.Execute());
				rhiDevice.EndFrame();
			}
			EXPECT_TRUE(sky.IsEnvBrdfLutReadyForSampling(kFrame + 1)) << "焼いた次のフレームからは読める";
			// シーンが積んだアップロードを片付けてから壊す(GpuUploadManager は未完了の転送を残したまま破棄できない)。
			system.GetUploads().Flush();
			system.GetDevice().WaitIdle();
			system.GetUploads().RetireCompleted();
		}
	}
}
