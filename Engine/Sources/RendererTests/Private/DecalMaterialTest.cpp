#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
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
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Quaternion.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <gtest/gtest.h>
#include "TestCVars.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

// デカールのマテリアル(Blend Mode = Decal。Docs/Design/Decal.md)のパイプライン全体のテスト。
// 床の板(既定マテリアル: 灰 0.5・粗さ 0.5)の上に、テスト用のデカールマテリアル(Passes/DecalTest.slang。色 = デカールの tint・
// 粗さ 0.9・金属 0.7・法線 = 接線空間 (0.6, 0, 0.8))を置き、デバッグ表示(ベースカラー・粗さ・法線)で G-Buffer を読み返す。
//   - つないだ出力だけを書く(色だけ / 粗さ・金属だけ / 法線だけ)
//   - 違うマテリアル(PSO)の 2 つが重なると sortOrder の後勝ち
//   - カメラが箱の中でも描ける(裏面 + 深度テストなしの組)
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		constexpr uint32_t kSize{ 128 };
		constexpr uint32_t kRowPitch{ (kSize * 4 + 255) & ~255u };
		constexpr uint32_t kCenter{ kSize / 2 };
		constexpr uint32_t kOutsideX{ 105 }; // 板の上・デカールの箱の外(板 ±1 m、箱 ±0.5 m、カメラは 2 m 手前・縦の画角 60°)

		/** XY 平面の板(±1。z = 0・法線 -Z = カメラ向き)。 */
		RenderMeshData MakePlane()
		{
			RenderMeshData mesh{};
			const float corners[4][2]{ { -1.0f, -1.0f }, { 1.0f, -1.0f }, { -1.0f, 1.0f }, { 1.0f, 1.0f } };
			for (const auto& corner : corners)
			{
				StaticMeshVertex v{};
				v.position[0] = corner[0];
				v.position[1] = corner[1];
				v.normal[2] = -1.0f;
				v.uv[0] = corner[0] * 0.5f + 0.5f;
				v.uv[1] = corner[1] * 0.5f + 0.5f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 2, 1, 1, 2, 3 }; // 幾何法線 -Z の巻き順(LitTranslucencyPipelineTest と同じ向き)
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -1.0f, -1.0f, 0.0f };
			mesh.boundsMax = Vector3f{ 1.0f, 1.0f, 0.0f };
			return mesh;
		}

		struct Pixel final
		{
			int32_t r{ 0 };
			int32_t g{ 0 };
			int32_t b{ 0 };
		};

		class DecalMaterialTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
					.validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
				if (!device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_system = std::make_unique<RenderSystem>(std::move(device));
				_scene = std::make_unique<RenderScene>(*_system);
				_pool = std::make_unique<RenderGraphResourcePool>(_system->GetDevice());
				_materialShaders = std::make_unique<MaterialShaderCache>(_system->GetDevice(), _system->GetShaderLibrary());
				_cvars = std::make_unique<ScopedCVars>();
				(void)_cvars->Set(u8"r.AA", u8"0");
				(void)_cvars->Set(u8"r.SSR", u8"0");
				(void)_cvars->Set(u8"r.SSAO.Quality", u8"0");
				(void)_cvars->Set(u8"r.VolumetricClouds", u8"0");
				(void)_cvars->Set(u8"r.VolumetricFog", u8"0");
				(void)_cvars->Set(u8"r.AutoExposure", u8"0");
				(void)_cvars->Set(u8"r.VisBuffer.Occlusion", u8"0");
				(void)_cvars->Set(u8"r.Decal", u8"1");

				GpuMaterial floor{};
				floor.baseColor[0] = 0.5f;
				floor.baseColor[1] = 0.5f;
				floor.baseColor[2] = 0.5f;
				floor.baseColor[3] = 1.0f;
				floor.roughness = 0.5f;
				floor.metallic = 0.0f;
				MeshMaterialBinding binding{};
				binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.rtDefaultMaterialLayout = true;
				binding.paramOffset = _scene->GetMaterialSystem().RegisterBlock(
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(&floor), sizeof(floor) });
				// デカールのテストマテリアルはパラメータを読まない(4B のダミー)。
				const uint32_t dummy{ 0 };
				_decalParamOffset = _scene->GetMaterialSystem().RegisterBlock(
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(&dummy), sizeof(dummy) });

				RenderMeshData meshData{ MakePlane() };
				BuildMeshlets(meshData);
				_plane = StaticMeshRenderResource::Create(_system->GetDevice(), _system->GetUploads(), meshData, u8"DecalTestPlane");
				_mesh = _scene->GetMeshFeature().AcquireMesh(_plane, { binding }, Matrix44f::Identity);
				(void)_system->GetOrCreateViewportPipeline(1);
				ASSERT_TRUE(_postProcess.Edit<ExposureParams>([](ExposureParams& exposure) { exposure.mode = ExposureMode::Manual; }));
			}

			void TearDown() override
			{
				if (!_system)
				{
					return;
				}
				for (const DecalHandle handle : _decals)
				{
					_scene->GetDecalFeature().ReleaseDecal(handle);
				}
				_scene->GetMeshFeature().ReleaseMesh(_mesh);
				_system->GetDevice().WaitIdle();
				_plane.Destroy(_system->GetDevice());
				_system->GetDevice().WaitIdle();
				_cvars.reset();
				_materialShaders.reset();
				_pool.reset();
				_scene.reset();
				_system.reset();
			}

			/** テスト用のデカールマテリアル(Passes.DecalTest の entry)の PSO 2 本。hash を変えると別マテリアル(別 PSO)になる。 */
			DecalDesc MakeDecal(const char* entry, const char* hash, const float r, const float g, const float b, const int32_t sortOrder)
			{
				const Span<const std::byte> ps{ _system->GetShaderLibrary().GetBytecode("Passes.DecalTest", entry) };
				DecalDesc desc{};
				desc.position = Vector3f{ 0.0f, 0.0f, 0.0f };
				desc.rotation = Quaternion::FromRotationY(Math::Pi); // ローカル +Z(投影の逆)= ワールド -Z(板の表 = カメラ側)
				desc.halfExtents = Vector3f{ 0.5f, 0.5f, 0.5f };
				desc.tint[0] = r;
				desc.tint[1] = g;
				desc.tint[2] = b;
				desc.sortOrder = sortOrder;
				desc.outsidePipeline = _materialShaders->GetOrCreate(hash, ps, MaterialVertexPath::DecalOutside);
				desc.insidePipeline = _materialShaders->GetOrCreate(hash, ps, MaterialVertexPath::DecalInside);
				desc.paramOffset = _decalParamOffset;
				return desc;
			}

			void AddDecal(const DecalDesc& desc)
			{
				EXPECT_TRUE(desc.outsidePipeline.IsValid());
				EXPECT_TRUE(desc.insidePipeline.IsValid());
				_decals.push_back(_scene->GetDecalFeature().AcquireDecal(desc));
			}

			/** viewMode で描いて最終出力(B8G8R8A8)を読み返す。cameraZ = カメラの z(-Z の側から +Z を見る)。 */
			std::vector<uint8_t> Render(const ViewMode mode, const float cameraZ = -2.0f)
			{
				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, cameraZ }) };
				const Matrix44f worldToView{ cameraToWorld.InverseFast() };
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.05f) };
				rhi::Device& device{ _system->GetDevice() };
				const rhi::BufferHandle readback{ device.CreateBuffer({ .sizeInBytes = kRowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"DecalTestReadback" }) };
				constexpr uint32_t kFrames{ 3 }; // マテリアルの upload が落ち着くまで回して最後を読む
				for (uint32_t frame = 0; frame < kFrames; ++frame)
				{
					device.BeginFrame();
					_system->GetUploads().RetireCompleted();
					_system->GetUploads().Flush();
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(1);
					view.SetPostProcess(&_postProcess);
					RenderViewSettings settings{};
					settings.showGrid = false;
					settings.viewMode = mode;
					view.SetSettings(settings);
					view.SetFrameIndex(0);
					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, cameraZ };
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = 0;
					const rhi::TransientAllocation viewConstants{ device.AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ device, *_pool };
					const RGTextureHandle color{ _system->GetOrCreateViewportPipeline(1).Render(
						graph, _scene.get(), view, _system->GetOrCreateViewState(1)) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"DecalTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst,
							.memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"DecalTestCopy",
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
					device.WaitCpu(graph.Execute());
					device.EndFrame();
				}
				std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
				const auto* mapped{ static_cast<const uint8_t*>(device.GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < kSize; ++y)
				{
					std::memcpy(pixels.data() + static_cast<size_t>(y) * kSize * 4, mapped + y * kRowPitch, kSize * 4);
				}
				device.DestroyBuffer(readback);
				device.WaitIdle();
				return pixels;
			}

			static Pixel At(const std::vector<uint8_t>& image, const uint32_t x, const uint32_t y)
			{
				const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
				return Pixel{ image[i + 2], image[i + 1], image[i] }; // B8G8R8A8
			}

			std::unique_ptr<RenderSystem> _system{};
			std::unique_ptr<RenderScene> _scene{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::unique_ptr<ScopedCVars> _cvars{};
			PostProcessSnapshot _postProcess{};
			StaticMeshRenderResource _plane{};
			MeshHandle _mesh{};
			uint32_t _decalParamOffset{ 0 };
			std::vector<DecalHandle> _decals{};
		};
	}

	TEST_F(DecalMaterialTest, ColorOnlyDecalChangesBaseColorInsideTheBoxOnly)
	{
		AddDecal(MakeDecal("PsDecalTestColor", "decal-test-color", 1.0f, 0.0f, 0.0f, 0));
		const std::vector<uint8_t> baseColor{ Render(ViewMode::BaseColor) };
		const Pixel inside{ At(baseColor, kCenter, kCenter) };
		const Pixel outside{ At(baseColor, kOutsideX, kCenter) };
		EXPECT_GT(inside.r, 200) << "箱の中 = デカールの色(赤)";
		EXPECT_LT(inside.g, 30);
		EXPECT_NEAR(outside.r, outside.g, 3) << "箱の外 = 板の灰のまま";
		EXPECT_GT(outside.g, 60);

		// 色だけのデカールは粗さを変えない(つないでいない出力は書かない)。
		const std::vector<uint8_t> roughness{ Render(ViewMode::Roughness) };
		EXPECT_NEAR(At(roughness, kCenter, kCenter).g, At(roughness, kOutsideX, kCenter).g, 2);
	}

	TEST_F(DecalMaterialTest, RoughnessMetallicOnlyDecalLeavesBaseColor)
	{
		AddDecal(MakeDecal("PsDecalTestRoughnessMetallic", "decal-test-rm", 1.0f, 0.0f, 0.0f, 0));
		const std::vector<uint8_t> roughness{ Render(ViewMode::Roughness) };
		EXPECT_GT(At(roughness, kCenter, kCenter).g, At(roughness, kOutsideX, kCenter).g + 40)
			<< "箱の中の粗さ = 0.9(板は 0.5)";
		const std::vector<uint8_t> baseColor{ Render(ViewMode::BaseColor) };
		const Pixel inside{ At(baseColor, kCenter, kCenter) };
		EXPECT_NEAR(inside.r, inside.g, 3) << "色は書かない = 板の灰のまま(tint の赤が出たら書いている)";
	}

	TEST_F(DecalMaterialTest, NormalOnlyDecalChangesNormalOnly)
	{
		const std::vector<uint8_t> before{ Render(ViewMode::WorldNormal) };
		AddDecal(MakeDecal("PsDecalTestNormal", "decal-test-normal", 1.0f, 0.0f, 0.0f, 0));
		const std::vector<uint8_t> after{ Render(ViewMode::WorldNormal) };
		const Pixel centerBefore{ At(before, kCenter, kCenter) };
		const Pixel centerAfter{ At(after, kCenter, kCenter) };
		const int32_t change{ std::abs(centerBefore.r - centerAfter.r) + std::abs(centerBefore.g - centerAfter.g)
			+ std::abs(centerBefore.b - centerAfter.b) };
		EXPECT_GT(change, 30) << "箱の中の法線が傾く";
		const Pixel outsideBefore{ At(before, kOutsideX, kCenter) };
		const Pixel outsideAfter{ At(after, kOutsideX, kCenter) };
		EXPECT_NEAR(outsideBefore.r, outsideAfter.r, 2);
		EXPECT_NEAR(outsideBefore.g, outsideAfter.g, 2);
		const std::vector<uint8_t> baseColor{ Render(ViewMode::BaseColor) };
		const Pixel inside{ At(baseColor, kCenter, kCenter) };
		EXPECT_NEAR(inside.r, inside.g, 3) << "色は書かない";
	}

	TEST_F(DecalMaterialTest, OverlapOfDifferentMaterialsFollowsSortOrder)
	{
		// 違うマテリアル(別 PSO)の 2 つ。sortOrder が大きい方が後 = 上。
		AddDecal(MakeDecal("PsDecalTestColor", "decal-test-red", 1.0f, 0.0f, 0.0f, 1));
		AddDecal(MakeDecal("PsDecalTestColor", "decal-test-green", 0.0f, 1.0f, 0.0f, 0));
		const Pixel redOnTop{ At(Render(ViewMode::BaseColor), kCenter, kCenter) };
		EXPECT_GT(redOnTop.r, 200);
		EXPECT_LT(redOnTop.g, 30);

		_scene->GetDecalFeature().UpdateDecal(_decals[0], MakeDecal("PsDecalTestColor", "decal-test-red", 1.0f, 0.0f, 0.0f, 0));
		_scene->GetDecalFeature().UpdateDecal(_decals[1], MakeDecal("PsDecalTestColor", "decal-test-green", 0.0f, 1.0f, 0.0f, 1));
		const Pixel greenOnTop{ At(Render(ViewMode::BaseColor), kCenter, kCenter) };
		EXPECT_GT(greenOnTop.g, 200);
		EXPECT_LT(greenOnTop.r, 30);
	}

	TEST_F(DecalMaterialTest, DrawsWhenTheCameraIsInsideTheBox)
	{
		DecalDesc desc{ MakeDecal("PsDecalTestColor", "decal-test-inside", 1.0f, 0.0f, 0.0f, 0) };
		desc.halfExtents = Vector3f{ 0.5f, 0.5f, 1.0f }; // 奥行き ±1 m = カメラ(z = -0.6)が箱の中
		AddDecal(desc);
		const Pixel inside{ At(Render(ViewMode::BaseColor, -0.6f), kCenter, kCenter) };
		EXPECT_GT(inside.r, 200) << "カメラが箱の中(裏面 + 深度テストなしの組)でも描く";
		EXPECT_LT(inside.g, 30);
	}
}
