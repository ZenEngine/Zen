#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>

// GI のエネルギーの大きさ(UeSceneComparison_Findings.md の S4: Venice の日陰が UE の 6 倍明るい)。答えが計算で分かる場面で、
// プローブ経由の照り返しが正しい強さかを確かめる。
//
// 場面: 広い床(反射率 a)を真上からの太陽(照度 E)で照らし、高さ h に下向きの板(反射率 b)を置く。空も他の光も無い。
//   - 日の当たる床の放射輝度 = a·E/π(直接光)。
//   - 板の下面は床だけを見る(半球の放射輝度 a·E/π が一様)→ 放射照度 = π·(a·E/π) = a·E。ただし真下の床は板の影
//     (半角 θ、tanθ = (板の半幅)/h)で暗く、その分の余弦重みつき立体角 sin²θ だけ欠ける。
//   - 下面の放射輝度 = b·a·E·(1 - sin²θ)/π。
// よって (下面 ÷ 日の当たる床) = b·(1 - sin²θ)。太陽の強さ・露出・π の扱いは比で消え、GI の倍率だけが残る。
namespace zen::test
{
	namespace
	{
		const Quaternion kLookUp{ Quaternion::FromRotationX(Math::Pi * 0.5f) };     // 視線(-Z)を +Y へ
		const Quaternion kLookDown{ Quaternion::FromRotationX(-Math::Pi * 0.5f) };  // 視線(-Z)を -Y へ
	}

	TEST(GiEnergy, ReceiverUnderSunlitFloorMatchesAnalyticRatio)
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

			const float floorAlbedo{ 0.5f };
			const float receiverAlbedo{ 0.5f };
			const float height{ 3.0f };
			const float receiverHalf{ 0.5f };
			GiBoxScene boxes{ system, scene };
			boxes.AddBox(Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 200.0f, 1.0f, 200.0f }, floorAlbedo, floorAlbedo, floorAlbedo); // 床(上面 y = 0)
			boxes.AddBox(Vector3f{ 0.0f, height + 0.05f, 0.0f }, Vector3f{ receiverHalf * 2.0f, 0.1f, receiverHalf * 2.0f },
				receiverAlbedo, receiverAlbedo, receiverAlbedo); // 板(下面 y = h)

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.direction[1] = -1.0f; // 真下へ
			const DirectionalLightHandle sunHandle{ scene.GetDirectionalLightFeature().AcquireLight(sun, true) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			// 板の真下の床から見上げる(画面の全面が板の下面)/ 板から離れた日の当たる床を見下ろす。
			const PipelineCaptureDesc receiverView{ MakeGiView(Vector3f{ 0.0f, 0.3f, 0.0f }, kLookUp, Math::Pi * 15.0f / 180.0f, postProcess, 1) };
			const PipelineCaptureDesc floorView{ MakeGiView(Vector3f{ 20.0f, 1.0f, 0.0f }, kLookDown, Math::Pi * 30.0f / 180.0f, postProcess, 2) };
			uint64_t frameCounter{ 0 };

			const uint32_t bakeFrames{ BakeStaticGiVolume(system, scene, pool, receiverView, frameCounter, u8"gi.bakevolume 1") };
			ASSERT_NE(bakeFrames, 0u) << "GI プローブのベイクが始まらない / 終わらない";
			const LinearMean receiver{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, receiverView, 6, frameCounter)) };
			const LinearMean floor{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, floorView, 6, frameCounter)) };

			const double sinTheta{ receiverHalf / std::sqrt(receiverHalf * receiverHalf + height * height) };
			const double expected{ receiverAlbedo * (1.0 - sinTheta * sinTheta) };
			const double ratio{ floor.Rgb() > 0.0 ? receiver.Rgb() / floor.Rgb() : 0.0 };
			std::printf("[gi energy] 板の下面 %.5f / 日の当たる床 %.5f / 比 %.4f(期待 %.4f = b·(1 - sin²θ))/ 比 ÷ 期待 %.3f / ベイク %u フレーム\n",
				receiver.Rgb(), floor.Rgb(), ratio, expected, expected > 0.0 ? ratio / expected : 0.0, bakeFrames);
			EXPECT_GT(floor.Rgb(), 0.05) << "前提: 日の当たる床が暗すぎる(露出を見直す)";
			EXPECT_LT(floor.Rgb(), 0.6) << "前提: 日の当たる床がトーンマップの肩に入っている(露出を見直す)";
			EXPECT_NEAR(ratio / expected, 1.0, 0.2) << "GI の照り返しの強さが解析と合わない";

			scene.GetDirectionalLightFeature().ReleaseLight(sunHandle);
			boxes.Release();
		}
	}
}
