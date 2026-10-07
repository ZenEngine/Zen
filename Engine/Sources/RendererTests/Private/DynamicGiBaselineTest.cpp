#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <cstdint>
#include <cstdio>
#include <memory>

// 動的 GI の比較基準(Docs/Design/DynamicGlobalIlluminationPlan.md M0)。箱だけの小さなシーンを実パイプラインで撮り、
// 「GI 無し」「静的ベイク(gi.bakevolume)」を同じカメラ・露出で比べる。空は置かない(スカイライト無し)= 影の中の受光面に届く光は
// GI の反射光だけ。数値は標準出力に残す(以後の段階の比較元)。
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

		const Quaternion kLookUp{ Quaternion::FromRotationX(Math::Pi * 0.5f) };    // 視線(-Z)を +Y へ
		const Quaternion kLookPlusX{ Quaternion::FromRotationY(-Math::Pi * 0.5f) }; // 視線(-Z)を +X へ
	}

	// 白い床と赤い壁に太陽が当たり、その上の白い庇の下面(太陽は当たらない・空は無い)が反射光だけで照らされる。
	//   - ベイク前: 庇の下面は黒(環境光が無い)。
	//   - ベイク後: 明るくなり(GI がゼロのままでは通らない)、赤い壁の色が移る(R > G)。
	TEST(DynamicGiBaseline, ColorBleedOntoShadowedReceiver)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		if (!device->SupportsRayTracing())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブのベイクに DXR が要る)。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0")); // 空の環境光なし = 影の中へ届くのは反射光だけ

			GiBoxScene boxes{ system, scene };
			boxes.AddBox(Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 14.0f, 1.0f, 8.0f }, 0.8f, 0.8f, 0.8f);   // 床(上面 y = 0)
			boxes.AddBox(Vector3f{ 3.25f, 2.0f, 0.0f }, Vector3f{ 0.5f, 5.0f, 8.0f }, 0.8f, 0.05f, 0.05f); // 赤い壁(-X 面が x = 3)
			boxes.AddBox(Vector3f{ 1.25f, 4.25f, 0.0f }, Vector3f{ 4.5f, 0.5f, 8.0f }, 0.8f, 0.8f, 0.8f);  // 庇(下面 y = 4、x = -1..3.5)
			// 太陽は -X の上から。庇の縁(x = -1, y = 4)をかすめた光が壁の y < 2 と、庇の下の床まで届く。
			const DirectionalLightHandle sun{ AddSun(scene, Vector3f{ 1.0f, -0.5f, 0.0f }, 4.0f) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			// 庇の下から真上を見る(画面の全面が庇の下面)。
			const PipelineCaptureDesc view{ MakeGiView(Vector3f{ 1.0f, 0.3f, 0.0f }, kLookUp, Math::Pi * 50.0f / 180.0f, postProcess) };
			uint64_t frameCounter{ 0 };

			const LinearMean before{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, 6, frameCounter)) };
			const uint32_t bakeFrames{ BakeStaticGiVolume(system, scene, pool, view, frameCounter, u8"gi.bakevolume 1") };
			ASSERT_NE(bakeFrames, 0u) << "GI プローブのベイクが始まらない / 終わらない";
			const LinearMean after{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, 6, frameCounter)) };

			std::printf("[dgi baseline] 色移り: ベイク前 RGB = (%.5f, %.5f, %.5f) / 静的ベイク後 RGB = (%.5f, %.5f, %.5f) R/G = %.3f / ベイク %u フレーム\n",
				before.r, before.g, before.b, after.r, after.g, after.b, after.g > 0.0 ? after.r / after.g : 0.0, bakeFrames);
			EXPECT_LT(before.Rgb(), 0.002) << "前提: 環境光が無いので、ベイク前の庇の下面は黒";
			EXPECT_GT(after.g, 0.01) << "静的ベイク後も庇の下面が暗いまま(反射光が届いていない)";
			// 実測(2026-10-08、RTX 3070、静的ベイク 3 スイープ・最小間隔 1 m): RGB = (0.304, 0.181, 0.181)、R/G = 1.68。
			EXPECT_GT(after.r, after.g * 1.3) << "赤い壁の色が庇の下面へ移っていない";

			scene.GetDirectionalLightFeature().ReleaseLight(sun);
			boxes.Release();
		}
	}

	// 薄い壁(厚さ 0.2 m)を挟んだ「太陽の当たる側」と「閉じた暗室」。暗室へは光の経路が無い(空も無い)ので、暗室の中が明るければ漏れ。
	// 同じシーンの明るい側の庇の下面(反射光で照らされる)を対照に撮り、全体を黒くしても通る指標にしない。
	TEST(DynamicGiBaseline, ThinWallDarkRoomLeak)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		if (!device->SupportsRayTracing())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブのベイクに DXR が要る)。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));

			GiBoxScene boxes{ system, scene };
			const float w{ 0.8f };
			boxes.AddBox(Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 14.0f, 1.0f, 8.0f }, w, w, w);  // 床(上面 y = 0)
			// 暗室: 内寸 x = 0.2..4、y = 0..3、z = -2..2。
			boxes.AddBox(Vector3f{ 0.1f, 1.5f, 0.0f }, Vector3f{ 0.2f, 3.0f, 4.4f }, w, w, w);    // 薄い壁(x = 0..0.2)
			boxes.AddBox(Vector3f{ 4.15f, 1.5f, 0.0f }, Vector3f{ 0.3f, 3.0f, 4.4f }, w, w, w);   // 奥の壁
			boxes.AddBox(Vector3f{ 2.15f, 3.15f, 0.0f }, Vector3f{ 4.3f, 0.3f, 4.4f }, w, w, w);  // 天井
			boxes.AddBox(Vector3f{ 2.15f, 1.5f, 2.1f }, Vector3f{ 4.3f, 3.0f, 0.2f }, w, w, w);   // +Z の壁
			boxes.AddBox(Vector3f{ 2.15f, 1.5f, -2.1f }, Vector3f{ 4.3f, 3.0f, 0.2f }, w, w, w);  // -Z の壁
			// 明るい側の庇(下面 y = 3、x = -3..0)。太陽(45°)は庇の下の床を照らし、庇の下面には当たらない。
			boxes.AddBox(Vector3f{ -1.5f, 3.15f, 0.0f }, Vector3f{ 3.0f, 0.3f, 4.4f }, w, w, w);
			const DirectionalLightHandle sun{ AddSun(scene, Vector3f{ 1.0f, -1.0f, 0.0f }, 4.0f) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			// 暗室の中から奥の壁を見る / 明るい側の庇の下から真上を見る。
			const PipelineCaptureDesc darkView{ MakeGiView(Vector3f{ 1.0f, 1.5f, 0.0f }, kLookPlusX, Math::Pi * 60.0f / 180.0f, postProcess, 1) };
			const PipelineCaptureDesc brightView{ MakeGiView(Vector3f{ -1.5f, 0.3f, 0.0f }, kLookUp, Math::Pi * 50.0f / 180.0f, postProcess, 2) };
			uint64_t frameCounter{ 0 };

			const LinearMean darkBefore{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, darkView, 6, frameCounter)) };
			const uint32_t bakeFrames{ BakeStaticGiVolume(system, scene, pool, darkView, frameCounter, u8"gi.bakevolume 1") };
			ASSERT_NE(bakeFrames, 0u) << "GI プローブのベイクが始まらない / 終わらない";
			const LinearMean darkAfter{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, darkView, 6, frameCounter)) };
			const LinearMean brightAfter{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, brightView, 6, frameCounter)) };

			const double leakRatio{ brightAfter.Rgb() > 0.0 ? darkAfter.Rgb() / brightAfter.Rgb() : 0.0 };
			std::printf("[dgi baseline] 薄壁: 暗室 ベイク前 %.5f → 静的ベイク後 %.5f / 明るい側の庇の下面 %.5f / 漏れ比(暗室 ÷ 庇) = %.4f / ベイク %u フレーム\n",
				darkBefore.Rgb(), darkAfter.Rgb(), brightAfter.Rgb(), leakRatio, bakeFrames);
			EXPECT_LT(darkBefore.Rgb(), 0.002) << "前提: 環境光が無いので、ベイク前の暗室は黒";
			EXPECT_GT(brightAfter.Rgb(), 0.01) << "対照: 明るい側の庇の下面に反射光が届いていない(全体が黒いだけでは漏れなしと言えない)";
			// 実測(RTX 3070、静的ベイク 3 スイープ・最小間隔 1 m): 2026-10-08 = 暗室 0.0000 / 庇 0.362。ヒット点の間接光を面の上そのもので
			// 引いていた頃(2026-10-06)は 0.025(RtSurfaceLighting の法線方向のずらしが無いと、薄壁の向こうの明るさがヒット面へ入る)。
			// しきい値はその故障を落とせる値。許容する見た目からの基準は未確定(M3 で高サンプル参照から決める)。
			EXPECT_LT(leakRatio, 0.01) << "閉じた暗室が、薄壁の向こうの光で明るくなっている(漏れ)";

			scene.GetDirectionalLightFeature().ReleaseLight(sun);
			boxes.Release();
		}
	}
}
