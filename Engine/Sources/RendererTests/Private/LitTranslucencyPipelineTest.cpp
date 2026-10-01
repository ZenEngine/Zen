#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <gtest/gtest.h>
#include "TestUniformCube.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <vector>

// ライティング付きの半透明(Docs/Design/LitTranslucency.md §3)のパイプライン全体のテスト。
// 同じ板を Opaque(G-Buffer + 遅延ライティング)と Translucent(opacity 1・forward の ForwardSurfaceRadiance)で
// フル RenderPipeline に描き、画素が一致することを見る。半透明パスへの照明資源(太陽の CSM・クラスタのローカルライト・
// 環境光)の gather / fill / Read 宣言のどれかが漏れると、半透明側だけ暗くなって落ちる。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		/** XY 平面の板(±1。z = 0・法線 -Z = カメラ向き)。8×8 に分割して点光源の減衰を面内で振る。 */
		RenderMeshData MakePlane()
		{
			constexpr uint32_t kCells{ 8 };
			RenderMeshData mesh{};
			for (uint32_t y = 0; y <= kCells; ++y)
			{
				for (uint32_t x = 0; x <= kCells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = -1.0f + 2.0f * static_cast<float>(x) / kCells;
					v.position[1] = -1.0f + 2.0f * static_cast<float>(y) / kCells;
					v.normal[2] = -1.0f;
					v.uv[0] = static_cast<float>(x) / kCells;
					v.uv[1] = static_cast<float>(y) / kCells;
					mesh.vertices.push_back(v);
				}
			}
			for (uint32_t y = 0; y < kCells; ++y)
			{
				for (uint32_t x = 0; x < kCells; ++x)
				{
					const uint32_t i0{ y * (kCells + 1) + x };
					const uint32_t i1{ i0 + 1 };
					const uint32_t i2{ i0 + kCells + 1 };
					const uint32_t i3{ i2 + 1 };
					// 幾何法線 -Z の巻き順(MeshletVisBufferTest の MakeQuadMesh と同じ向き)。
					mesh.indices.insert(mesh.indices.end(), { i0, i2, i1, i1, i2, i3 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -1.0f, -1.0f, 0.0f };
			mesh.boundsMax = Vector3f{ 1.0f, 1.0f, 0.0f };
			return mesh;
		}
	}

	TEST(LitTranslucencyPipeline, TranslucentOpacityOneMatchesOpaque)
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

			// 決定性: テンポラル・ノイズ・SSAO・SSR・Bloom・フォグ・雲を止める(Opaque と Translucent の差を照明だけにする)。
			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.AA 0");
			(void)console.Execute(u8"r.SSR 0");
			(void)console.Execute(u8"r.SSAO.Quality 0");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.VolumetricFog 0");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.VisBuffer.Occlusion 0");

			// 2 種: 値域内の誘電体と、値域外(baseColor > 1 / < 0・metallic > 1・roughness > 1)。
			// 遅延は G-Buffer の UNORM 書き込みで [0,1] に収まる = forward も同じ見た目になること。
			struct MaterialCase
			{
				const char* name;
				float baseColor[3];
				float roughness;
				float metallic;
			};
			constexpr MaterialCase kMaterialCases[]{
				{ "in-range", { 0.7f, 0.6f, 0.5f }, 0.5f, 0.0f },
				{ "out-of-range", { 1.4f, 0.6f, -0.3f }, 1.6f, 1.8f },
			};
			uint32_t paramOffsets[std::size(kMaterialCases)]{};
			for (size_t i{ 0 }; i < std::size(kMaterialCases); ++i)
			{
				GpuMaterial material{};
				material.baseColor[0] = kMaterialCases[i].baseColor[0];
				material.baseColor[1] = kMaterialCases[i].baseColor[1];
				material.baseColor[2] = kMaterialCases[i].baseColor[2];
				material.baseColor[3] = 1.0f; // opacity 1
				material.roughness = kMaterialCases[i].roughness;
				material.metallic = kMaterialCases[i].metallic;
				paramOffsets[i] = scene.GetMaterialSystem().RegisterBlock(Span<const std::byte>{
					reinterpret_cast<const std::byte*>(&material), sizeof(material) });
			}

			// 環境光: 一様な環境キューブ(空 SH + プリフィルタ + EnvBRDF LUT が半透明へ届くことを見る)。
			std::vector<rhi::TextureHandle> ownedTextures{};
			system.GetDevice().BeginFrame();
			const uint32_t cubeSrv{ CreateUniformCubeSrv(system.GetDevice(), 2.0f, ownedTextures) };
			system.GetDevice().EndFrame();
			scene.GetSkyLightFeature().SetCubeSource(cubeSrv);
			scene.GetSkyLightFeature().SetCubeSourceTransform(0.0f, 1.0f);

			GpuDirectionalLight sun{};
			sun.intensity = 1.5f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.5f;
			sun.direction[2] = 0.8f; // 板(法線 -Z)の表側から当てる
			const DirectionalLightHandle sunHandle{ scene.GetDirectionalLightFeature().AcquireLight(sun, true) };
			GpuPointLight point{};
			point.color[0] = 1.0f;
			point.color[1] = 0.5f;
			point.color[2] = 0.2f;
			point.intensity = 3.0f;
			point.position[0] = 0.4f;
			point.position[1] = 0.3f;
			point.position[2] = -0.8f;
			point.radius = 3.0f;
			const PointLightHandle pointHandle{ scene.GetPointLightFeature().AcquireLight(point, false) };

			MaterialShaderCache materialShaders{ system.GetDevice(), system.GetShaderLibrary() };
			MeshMaterialBinding opaque{};
			opaque.pipeline = materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
			opaque.resolvePipeline = materialShaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			opaque.rtDefaultMaterialLayout = true;
			MeshMaterialBinding translucent{};
			translucent.translucent = true;
			translucent.forwardPipeline = materialShaders.GetOrCreate("lit-translucency-pipeline-test",
				system.GetShaderLibrary().GetBytecode("Passes.MeshGBuffer", "PsMeshForwardLitDefaultTest"),
				MaterialVertexPath::TranslucentForward);
			ASSERT_TRUE(translucent.forwardPipeline.IsValid());

			RenderMeshData meshData{ MakePlane() };
			BuildMeshlets(meshData);
			StaticMeshRenderResource resource{ StaticMeshRenderResource::Create(
				system.GetDevice(), system.GetUploads(), meshData, u8"LitTranslucencyPlane") };

			constexpr uint32_t kSize{ 128 };
			constexpr uint32_t kRowPitch{ (kSize * 4 + 255) & ~255u }; // 最終出力 = トーンマップ後の B8G8R8A8
			constexpr uint32_t kBytes{ kRowPitch * kSize };
			// カメラ (0,0,-2) から +Z を見る(板を正面から)。
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.1f) };

			(void)system.GetOrCreateViewportPipeline(1);
			PostProcessSnapshot postProcess{};
			postProcess.Reset();
			ASSERT_TRUE(postProcess.Edit<ExposureParams>([](ExposureParams& exposure) { exposure.mode = ExposureMode::Manual; }));

			const auto renderImage = [&](const MeshMaterialBinding& binding)
			{
				const MeshHandle handle{ scene.GetMeshFeature().AcquireMesh(resource, { binding }, Matrix44f::Identity) };
				const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({ .sizeInBytes = kBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"LitTranslucencyReadback" }) };
				// 数フレーム回す(シャドウ・クラスタ・マテリアルの upload・環境キャプチャが落ち着くまで)。最後のフレームを読む。
				constexpr uint32_t kFrames{ 4 };
				for (uint32_t frame = 0; frame < kFrames; ++frame)
				{
					system.GetDevice().BeginFrame();
					system.GetUploads().RetireCompleted();
					system.GetUploads().Flush();
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(1);
					view.SetPostProcess(&postProcess);
					RenderViewSettings viewSettings{};
					viewSettings.showGrid = false;
					view.SetSettings(viewSettings);
					view.SetFrameIndex(0);
					PerViewConstants perView{};
					perView.viewProj = view.ViewProj();
					perView.invViewProj = view.ViewProj().InverseFast();
					perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, -2.0f };
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = 0;
					const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ system.GetDevice(), pool };
					const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1)) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"LitTranslucencyReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"LitTranslucencyCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
						});
					graph.Compile();
					system.GetDevice().WaitCpu(graph.Execute());
					system.GetDevice().EndFrame();
				}
				std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
				const auto* mapped{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < kSize; ++y)
				{
					std::memcpy(pixels.data() + static_cast<size_t>(y) * kSize * 4, mapped + y * kRowPitch, kSize * 4);
				}
				system.GetDevice().DestroyBuffer(readback);
				scene.GetMeshFeature().ReleaseMesh(handle);
				system.GetDevice().WaitIdle();
				return pixels;
			};
			for (size_t caseIndex{ 0 }; caseIndex < std::size(kMaterialCases); ++caseIndex)
			{
				SCOPED_TRACE(kMaterialCases[caseIndex].name);
				opaque.paramOffset = paramOffsets[caseIndex];
				translucent.paramOffset = paramOffsets[caseIndex];
				const std::vector<uint8_t> opaqueImage{ renderImage(opaque) };
				const std::vector<uint8_t> translucentImage{ renderImage(translucent) };
				ASSERT_TRUE(scene.GetSkyLightFeature().IsReadyForSampling()) << "前提: 環境キューブのキャプチャが済んでいる";

				// 板の内側(画面中央 ±1/4)だけを比べる(縁は背景との混ざり方が経路で違う)。最終出力は 8bit(トーンマップ後)。
				// G-Buffer は粗さ 8bit・法線 RG16F に量子化される = 数階調の差を許す。結線漏れ(太陽の影・ローカルライト・
				// 環境光のどれかが半透明に届かない)や値域の食い違いなら数十階調以上ずれる。
				int32_t worst{ 0 };
				int32_t brightest{ 0 };
				for (uint32_t y = kSize / 4; y < kSize * 3 / 4; ++y)
				{
					for (uint32_t x = kSize / 4; x < kSize * 3 / 4; ++x)
					{
						for (uint32_t c = 0; c < 3; ++c)
						{
							const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 + c };
							const int32_t a{ opaqueImage[i] };
							const int32_t b{ translucentImage[i] };
							brightest = (std::max)(brightest, a);
							worst = (std::max)(worst, a > b ? a - b : b - a);
						}
					}
				}
				const size_t center{ (static_cast<size_t>(kSize / 2) * kSize + kSize / 2) * 4 };
				std::printf("[littranslucency] %s 最大差=%d 階調 最大輝度=%d 中央 opaque=(%u %u %u) translucent=(%u %u %u)\n",
					kMaterialCases[caseIndex].name, worst, brightest, opaqueImage[center + 2], opaqueImage[center + 1], opaqueImage[center],
					translucentImage[center + 2], translucentImage[center + 1], translucentImage[center]);
				EXPECT_GT(brightest, 40) << "前提: 板が照らされている";
				EXPECT_LE(worst, 4) << "Opaque と Translucent(opacity 1)の照明が一致しない(半透明への照明資源の結線漏れ?)";
			}

			scene.GetPointLightFeature().ReleaseLight(pointHandle);
			scene.GetDirectionalLightFeature().ReleaseLight(sunHandle);
			resource.Destroy(system.GetDevice());
			system.GetDevice().WaitIdle();
			for (const rhi::TextureHandle texture : ownedTextures) { system.GetDevice().DestroyTexture(texture); }
			(void)console.Execute(u8"r.SSR 1");
			(void)console.Execute(u8"r.SSAO.Quality 2");
			system.GetDevice().WaitIdle();
		}
	}
}
