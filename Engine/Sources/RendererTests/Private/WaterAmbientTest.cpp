#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnRhi/Rhi.h>
#include <RayTracing/GiProbeVolume.h> // Renderer の Private(ベイク完了の判定だけに使う)
#include <gtest/gtest.h>
#include "TestCVars.h"
#include "TestPipelineCapture.h"
#include "TestUniformCube.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

// 水(海の半透明 forward)の環境光が遅延の材質と同じ経路で決まること(Ocean.md・SceneLighting.EvaluateAmbientDiffuseBase)。
//   1. 環境光が無い(スカイライト無し・平行光無し)= 水の環境光は 0。水専用の定数で補わない。
//   2. GI プローブボリューム(gi.bakevolume)を水も使う: 屋根の下の水面はベイク後に暗くなる(屋根が空を遮る分)。
namespace zen::test
{
	namespace
	{
		/** 中心原点・辺 1 の立方体(面ごとに頂点を分けた 24 頂点。外向き法線)。寸法と位置はインスタンスの変換で決める。 */
		RenderMeshData MakeUnitBox()
		{
			RenderMeshData mesh{};
			const float normals[6][3]{ { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
			for (uint32_t face = 0; face < 6; ++face)
			{
				const float* normal{ normals[face] };
				const uint32_t axis{ face / 2 };
				const uint32_t u{ (axis + 1) % 3 };
				const uint32_t v{ (axis + 2) % 3 };
				const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
				for (uint32_t corner = 0; corner < 4; ++corner)
				{
					StaticMeshVertex vertex{};
					vertex.position[axis] = normal[axis] * 0.5f;
					vertex.position[u] = (corner & 1u) != 0 ? 0.5f : -0.5f;
					vertex.position[v] = (corner & 2u) != 0 ? 0.5f : -0.5f;
					vertex.normal[0] = normal[0];
					vertex.normal[1] = normal[1];
					vertex.normal[2] = normal[2];
					vertex.uv[0] = (corner & 1u) != 0 ? 1.0f : 0.0f;
					vertex.uv[1] = (corner & 2u) != 0 ? 1.0f : 0.0f;
					mesh.vertices.push_back(vertex);
				}
				// u × v = +axis。法線が負の面は巻き順を反転して外向きに揃える。
				if (normal[axis] > 0.0f)
				{
					mesh.indices.insert(mesh.indices.end(), { base, base + 1, base + 2, base + 2, base + 1, base + 3 });
				}
				else
				{
					mesh.indices.insert(mesh.indices.end(), { base, base + 2, base + 1, base + 1, base + 2, base + 3 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, -0.5f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
			return mesh;
		}

		/** 手動露出(EV100)のポストプロセス。 */
		[[nodiscard]] PostProcessSnapshot MakeManualExposure(const float ev100)
		{
			PostProcessSnapshot postProcess{};
			postProcess.Reset();
			(void)postProcess.Edit<ExposureParams>([ev100](ExposureParams& exposure)
			{
				exposure.mode = ExposureMode::Manual;
				exposure.manualEV100 = ev100;
			});
			return postProcess;
		}

		/** 海面 y = 0 を camera から 1rad 見下ろす(画面の全面が水面)。波は時刻を固定して撮影同士で揃える。 */
		[[nodiscard]] PipelineCaptureDesc MakeOceanView(const Vector3f& camera, const PostProcessSnapshot& postProcess)
		{
			PipelineCaptureDesc desc{};
			desc.width = 64;
			desc.height = 64;
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromRotationX(-1.0f), camera) };
			desc.worldToView = cameraToWorld.InverseFast();
			desc.viewToClip = Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.1f);
			desc.cameraWs = camera;
			desc.postProcess = &postProcess;
			desc.timeSeconds = 1.0;
			return desc;
		}

		/** 撮影の平均(sRGB を線形へ戻してから平均する = 明るさの比を比べられる)。 */
		[[nodiscard]] double MeanLinear(const PipelineCapture& capture)
		{
			double sum{ 0.0 };
			uint64_t count{ 0 };
			for (size_t i = 0; i < capture.bgra.size(); ++i)
			{
				if (i % 4 == 3) { continue; }
				const double c{ static_cast<double>(capture.bgra[i]) / 255.0 };
				sum += c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
				++count;
			}
			return count == 0 ? 0.0 : sum / static_cast<double>(count);
		}

		/** 水の環境光だけを見る共通設定(時間的なノイズ・空間の他項を止める)。 */
		void SetWaterAmbientCVars(ScopedCVars& cvars)
		{
			(void)cvars.Set(u8"r.AA", u8"0");
			(void)cvars.Set(u8"r.AutoExposure", u8"0");
			(void)cvars.Set(u8"r.Bloom", u8"0");
			(void)cvars.Set(u8"r.VolumetricClouds", u8"0");
			(void)cvars.Set(u8"r.VolumetricFog", u8"0");
			(void)cvars.Set(u8"r.SSR", u8"0");
			(void)cvars.Set(u8"r.Ocean.Reflection", u8"0");        // 水面 SSR(屋根や空の映り込み)を止める
			(void)cvars.Set(u8"r.Ocean.AerialPerspective", u8"0"); // 大気の加算を止める(環境光と無関係に明るくなる)
		}
	}

	TEST(WaterAmbientPipeline, NoEnvironmentLightingLeavesWaterBlack)
	{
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

			ScopedCVars cvars{};
			SetWaterAmbientCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0")); // 空の IBL(SH・プリフィルタ)無し。平行光も置かない

			OceanFeature& ocean{ scene.GetOceanFeature() };
			OceanSettings settings{};
			settings.simulation.spectrum.resolution = 128;
			const OceanHandle oceanHandle{ ocean.Acquire(settings, Matrix44f::Identity, 1) };
			ASSERT_NE(ocean.GetInstance(oceanHandle), nullptr);

			// 露出をかなり上げる(EV100 = -4)。環境光が少しでも残れば水面が色付いて見える。
			const PostProcessSnapshot postProcess{ MakeManualExposure(-4.0f) };
			uint64_t frameCounter{ 0 };
			const PipelineCapture capture{ CapturePipelineFrames(system, scene, pool,
				MakeOceanView(Vector3f{ 10.0f, 10.0f, 10.0f }, postProcess), 4, frameCounter) };
			uint32_t maxChannel{ 0 };
			for (size_t i = 0; i < capture.bgra.size(); ++i)
			{
				if (i % 4 != 3) { maxChannel = (std::max)(maxChannel, static_cast<uint32_t>(capture.bgra[i])); }
			}
			std::printf("[water ambient] 環境光なし: 平均 RGB = (%.2f, %.2f, %.2f) / 最大 %u\n",
				capture.MeanR(), capture.MeanG(), capture.MeanB(), maxChannel);
			EXPECT_LT(capture.MeanRgb(), 1.0) << "環境光の無いシーンで水面が光っている(水専用の定数環境光が残っている?)";

			ocean.Release(oceanHandle);
			system.GetUploads().Flush();
			system.GetDevice().WaitIdle();
			system.GetUploads().RetireCompleted();
		}
	}

	TEST(WaterAmbientPipeline, GiProbeVolumeDarkensWaterUnderRoof)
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
			SetWaterAmbientCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.Ocean.ProfileDisable", u8"0"));
			// トーンマップは中間調が線形の GT(ACES は肩で比が縮み、ベイク前後の明るさの比が露出しだいで変わる)。
			ASSERT_TRUE(cvars.Set(u8"r.Tonemap", u8"1"));

			// 環境: 一様な空(放射輝度 2)。平行光は置かない = 水の明るさは環境光だけで決まる。
			std::vector<rhi::TextureHandle> ownedTextures{};
			system.GetDevice().BeginFrame();
			const uint32_t cubeSrv{ CreateUniformCubeSrv(system.GetDevice(), 2.0f, ownedTextures) };
			system.GetDevice().EndFrame();
			scene.GetSkyLightFeature().SetCubeSource(cubeSrv);
			scene.GetSkyLightFeature().SetCubeSourceTransform(0.0f, 1.0f);

			// 黒い屋根(60 × 1 × 60、底面 y = 5.5)と黒い床(水面下 y = -3.5..-2.5)。床はプローブ格子(= レイが当たる
			// インスタンスの AABB の和)を水面の高さまで広げ、下向きのレイも遮る(無いと下へ抜けたレイが空に数えられ、空可視率が 1 に
			// 張り付く)。黒 = 屈折で見える床の色・屋根の照り返しがベイクの前後で変わらない(水自身の環境光だけが変わる)。
			GpuMaterial black{}; // 既定の baseColor は 0.8 の灰色 = RGB を明示的に 0 にする
			black.baseColor[0] = 0.0f;
			black.baseColor[1] = 0.0f;
			black.baseColor[2] = 0.0f;
			black.baseColor[3] = 1.0f;
			black.roughness = 1.0f;
			const uint32_t blackParams{ scene.GetMaterialSystem().RegisterBlock(Span<const std::byte>{
				reinterpret_cast<const std::byte*>(&black), sizeof(black) }) };
			MaterialShaderCache materialShaders{ system.GetDevice(), system.GetShaderLibrary() };
			MeshMaterialBinding opaque{};
			opaque.pipeline = materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
			opaque.resolvePipeline = materialShaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			opaque.rtDefaultMaterialLayout = true;
			opaque.paramOffset = blackParams;
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			StaticMeshRenderResource box{ StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"WaterAmbientBox") };
			const MeshHandle roof{ scene.GetMeshFeature().AcquireMesh(box, { opaque }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 60.0f, 1.0f, 60.0f }, Quaternion::Identity, Vector3f{ 0.0f, 6.0f, 0.0f })) };
			const MeshHandle floor{ scene.GetMeshFeature().AcquireMesh(box, { opaque }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 60.0f, 1.0f, 60.0f }, Quaternion::Identity, Vector3f{ 0.0f, -3.0f, 0.0f })) };

			OceanFeature& ocean{ scene.GetOceanFeature() };
			OceanSettings settings{};
			settings.simulation.spectrum.resolution = 128;
			const OceanHandle oceanHandle{ ocean.Acquire(settings, Matrix44f::Identity, 1) };
			ASSERT_NE(ocean.GetInstance(oceanHandle), nullptr);

			const PostProcessSnapshot postProcess{ MakeManualExposure(13.0f) }; // 既定(EV100 16)より 3 段明るく(水面が 8bit で潰れない)
			const PipelineCaptureDesc view{ MakeOceanView(Vector3f{ 0.0f, 3.0f, 0.0f }, postProcess) };
			uint64_t frameCounter{ 0 };
			// 2 構成: 拡散だけ(r.Ocean.ProfileDisable 4 = 空のプリフィルタ・反射プローブを止める = 鏡面の環境光 0)と全部。
			// 拡散だけの構成で「拡散が GI を使っているか」を、差(全部 − 拡散だけ = 空の鏡面)で「空可視率が鏡面へ届くか」を見る。
			const auto capture = [&](const char8_t* profileDisable)
			{
				(void)cvars.Set(u8"r.Ocean.ProfileDisable", profileDisable);
				return MeanLinear(CapturePipelineFrames(system, scene, pool, view, 6, frameCounter));
			};
			const double diffuseBefore{ capture(u8"4") };
			const double fullBefore{ capture(u8"0") };

			// ベイク(gi.bakevolume 2 = 最小間隔 2m)。完了まで回す(ブリックを数フレームに分けて焼く)。
			(void)ConsoleRegistry::Get().Execute(u8"gi.bakevolume 2"); // 受理されたかは下のベイク完了で確かめる
			const GiProbeVolume& probes{ scene.GetGiProbeVolume() };
			for (uint32_t i = 0; i < 400 && !probes.VolumeSampleReady(); ++i)
			{
				(void)CapturePipelineFrames(system, scene, pool, view, 1, frameCounter);
			}
			ASSERT_TRUE(probes.VolumeSampleReady()) << "GI プローブのベイクが 400 フレームで終わらない";

			const double diffuseAfter{ capture(u8"4") };
			const double fullAfter{ capture(u8"0") };
			// しきい値の根拠(2026-10-02 実測。線形の平均の比 = ベイク後 / ベイク前): 正しい実装 = 拡散 0.39・鏡面 0.42。
			// 水の拡散を空 SH に戻すと拡散 0.62(床の鏡面が屈折越しに少し暗くなる分だけ下がる)、空可視率を渡さないと鏡面 0.94。
			// 両側に余裕を取って 0.5 / 0.65。
			const double specularBefore{ fullBefore - diffuseBefore };
			const double specularAfter{ fullAfter - diffuseAfter };
			std::printf("[water ambient] 屋根の下(線形の平均): 拡散だけ %.4f → %.4f / 空の鏡面(全部 − 拡散) %.4f → %.4f(ベイク前 → 後)\n",
				diffuseBefore, diffuseAfter, specularBefore, specularAfter);
			EXPECT_GT(diffuseBefore, 0.01) << "前提: ベイク前は空の環境光で水面が見える";
			EXPECT_GT(specularBefore, 0.01) << "前提: ベイク前は空の鏡面が水面に映る";
			EXPECT_LT(diffuseAfter, diffuseBefore * 0.5) << "屋根の下の水の拡散が GI プローブで暗くならない(水が GI を使っていない?)";
			EXPECT_LT(specularAfter, specularBefore * 0.65) << "屋根の下の水の空の鏡面が減らない(GI の空可視率が水へ届いていない?)";

			// gi.bakevolume は発行時に存在するシーンへの要求。後から作ったシーン(後で開いたレベル・後続のテスト)は受けない
			// (GiProbeVolume が生成時の世代を消化済みとして持つ)。受けると初回フレームで焼き始める。
			{
				RenderScene lateScene{ system };
				const MeshHandle lateBox{ lateScene.GetMeshFeature().AcquireMesh(box, { opaque }, Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 4.0f, 1.0f, 4.0f }, Quaternion::Identity, Vector3f{ 0.0f, 6.0f, 0.0f })) };
				PipelineCaptureDesc lateView{ view };
				lateView.viewId = 2;
				(void)CapturePipelineFrames(system, lateScene, pool, lateView, 3, frameCounter);
				const GiProbeVolume& lateProbes{ lateScene.GetGiProbeVolume() };
				EXPECT_FALSE(lateProbes.HasPendingVolumeWork() || lateProbes.VolumeSampleReady())
					<< "gi.bakevolume の後に作ったシーンが過去の要求を受けて焼き始めた";
				lateScene.GetMeshFeature().ReleaseMesh(lateBox);
				system.GetUploads().Flush();
				system.GetDevice().WaitIdle();
			}

			scene.GetMeshFeature().ReleaseMesh(roof);
			scene.GetMeshFeature().ReleaseMesh(floor);
			ocean.Release(oceanHandle);
			system.GetUploads().Flush();
			system.GetDevice().WaitIdle();
			system.GetUploads().RetireCompleted();
			box.Destroy(system.GetDevice());
			for (const rhi::TextureHandle texture : ownedTextures) { system.GetDevice().DestroyTexture(texture); }
		}
	}
}
