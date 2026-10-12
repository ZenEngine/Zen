#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <cstdint>
#include <cstdio>
#include <memory>

// 焼いた発光が GI に入る(Docs/Design/RtSurfaceBake.md §3.6 / §7)。光源の無い閉じた部屋に、発光だけの材質(焼く CS = Passes/RtSurfaceBakeTest の
// CsRtSurfaceBakeGlowTest)の箱を置き、静的ベイク(gi.bakevolume)の後に天井が照らされることを確かめる。発光はラスタの G-Buffer には無い
// (既定マテリアルのパイプラインで描く)ので、天井へ届く光はプローブのヒット面の発光だけ。
namespace zen::test
{
	namespace
	{
		const Quaternion kLookUp{ Quaternion::FromRotationX(Math::Pi * 0.5f) }; // 視線(-Z)を +Y へ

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
	}

	TEST(RtSurfaceBakeGi, BakedEmissiveLightsRoomThroughProbes)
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
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0")); // 空の環境光なし = 光は発光する箱だけ

			GiBoxScene boxes{ system, scene };
			AddPartitionRoom(boxes, 0.6f, false, PartitionKind::None); // 閉じた部屋(内寸 x = -3..3、y = 0..3、z = -2..2)

			// 発光する箱(床の上、部屋の左寄り)。ラスタは既定マテリアルのパイプライン(発光なし)、RT は焼いた面(発光あり)。
			MaterialShaderCache shaderCache{ system.GetDevice(), system.GetShaderLibrary() };
			const GlowBlock glow{ .tint = { 1.0f, 0.6f, 0.3f }, .emissiveScale = 20.0f };
			MeshMaterialBinding binding{};
			binding.pipeline = shaderCache.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = shaderCache.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.rtDefaultMaterialLayout = true;
			binding.paramOffset = scene.GetMaterialSystem().RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&glow), sizeof(glow) });
			binding.rtSurfaceBakePipeline = shaderCache.GetOrCreate("rt-surface-bake-glow",
				system.GetShaderLibrary().GetBytecode("Passes.RtSurfaceBakeTest", "CsRtSurfaceBakeGlowTest"), MaterialVertexPath::SurfaceBake);
			ASSERT_TRUE(binding.rtSurfaceBakePipeline.IsValid());
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource glowBox{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"GlowBox") };
			const MeshHandle glowHandle{ scene.GetMeshFeature().AcquireMesh(glowBox, { binding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -1.5f, 0.5f, 0.0f })) };

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			// 部屋の右側の床近くから真上(天井)を見る。箱は画面に入らない。
			const PipelineCaptureDesc view{ MakeGiView(Vector3f{ 1.5f, 0.3f, 0.0f }, kLookUp, Math::Pi * 50.0f / 180.0f, postProcess) };
			uint64_t frameCounter{ 0 };

			const LinearMean before{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, 6, frameCounter)) };
			// RT の読み手(GI のベイク)が来るまでは面を焼かない(RT の消費者ゲート。Docs/Design/RayTracing.md §1.1)。
			EXPECT_EQ(system.GetRtSurfaceBakeCache().BakeCount(binding.paramOffset), 0u) << "RT の読み手が無いのに面を焼いた";
			// ベイクの要求で開いた最初のフレームはまだ焼けていない = 静的ベイクは焼きが追いつくまで進まない
			// (検査は RayTracingConsumerGate.StaticBakeWaitsForSurfaceBake。ここの天井の明るさは待たなくても 0.2% しか変わらない)。
			const uint32_t bakeFrames{ BakeStaticGiVolume(system, scene, pool, view, frameCounter, u8"gi.bakevolume 1") };
			ASSERT_NE(bakeFrames, 0u) << "GI プローブのベイクが始まらない / 終わらない";
			EXPECT_GT(system.GetRtSurfaceBakeCache().BakeCount(binding.paramOffset), 0u) << "発光する箱の面が焼かれていない";
			const LinearMean after{ MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, 6, frameCounter)) };

			std::printf("[rt surface bake gi] 天井: ベイク前 RGB = (%.5f, %.5f, %.5f) / 静的ベイク後 RGB = (%.5f, %.5f, %.5f) / ベイク %u フレーム\n",
				before.r, before.g, before.b, after.r, after.g, after.b, bakeFrames);
			EXPECT_LT(before.Rgb(), 0.002) << "前提: 光源が無いので、ベイク前の天井は黒";
			EXPECT_GT(after.Rgb(), 0.005) << "焼いた発光が GI に入っていない(天井が暗いまま)";
			EXPECT_GT(after.r, after.b * 1.5) << "発光の色(橙)が天井へ移っていない";

			scene.GetMeshFeature().ReleaseMesh(glowHandle);
			boxes.Release();
			glowBox.Destroy(system.GetDevice());
		}
	}
}
