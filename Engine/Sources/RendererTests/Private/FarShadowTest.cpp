#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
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
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>
#include "TestCVars.h"
#include "TestPipelineCapture.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <memory>
#include <vector>

// 遠景影(Docs/Design/DistantShadows.md)の一気通貫テスト: 地形の稜線(キャスタ)→ FarTerrainShadow の深度描画 → 遅延ライティングの
// ComputeSunShadow(近景 CSM の外で遠景を引く)。受光面は標準マテリアルの板(地形の見た目に依存しない)。
// 判定は**同じ画素を r.Shadow.Far 1 / 0 で描いた差**で行う(法線・材質の差で誤判定しない)。
// GBV 付き(ValidationLevel::Full): 遠景パスの頂点読み(高さ / MaterialID の Texture2DArray)から消費までをこの 1 本で検証する。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSectors{ 4 };                       // 4×4 セクタ = 512m 角
		constexpr uint32_t kLodCount{ 3 };                      // LOD0 ×16 / LOD1 ×4 / LOD2(ルート)×1
		constexpr uint32_t kN{ kTerrainRenderSamplesPerNode };  // 257
		constexpr uint32_t kQ{ kTerrainRenderQuadsPerNode };    // 256
		constexpr uint32_t kGrid{ kSectors * kQ + 1 };          // 1025 サンプル(全体)
		constexpr float kSpacing{ 0.5f };
		constexpr float kHeightScale{ 400.0f };
		constexpr float kRidgeHeight{ 300.0f };
		constexpr float kRidgeZ0{ 200.0f };
		constexpr float kRidgeZ1{ 260.0f };

		/** 稜線(z∈[kRidgeZ0,kRidgeZ1] で高さ kRidgeHeight、他は 0)。holeZ0 < holeZ1 なら z がその範囲の稜線に穴(MaterialID 255)。 */
		struct TestTerrain final
		{
			std::vector<std::vector<uint16_t>> nodeHeights{};
			std::vector<std::vector<uint8_t>> nodeMaterials{};
			std::vector<TerrainNodeDesc> nodes{};
			TerrainRenderView view{};
			std::vector<uint16_t> heights{};   // kGrid² の全体(u16)
			std::vector<uint8_t> materials{};  // kGrid² の全体

			[[nodiscard]] static uint32_t GridW(const uint32_t lod) { return (kSectors + (1u << lod) - 1) >> lod; }
			[[nodiscard]] static uint32_t LodBase(const uint32_t lod)
			{
				// 粗 → 細(ルート先頭)。LOD l の先頭 = それより粗い段のノード数の和。
				uint32_t base{ 0 };
				for (uint32_t l{ kLodCount - 1 }; l > lod; --l) { base += GridW(l) * GridW(l); }
				return base;
			}

			void Build(const bool withHole, const float holeX0 = 0.0f, const float holeX1 = 0.0f)
			{
				heights.assign(static_cast<size_t>(kGrid) * kGrid, 0);
				materials.assign(static_cast<size_t>(kGrid) * kGrid, 0);
				for (uint32_t row{ 0 }; row < kGrid; ++row)
				{
					const float z{ static_cast<float>(row) * kSpacing };
					for (uint32_t col{ 0 }; col < kGrid; ++col)
					{
						const float x{ static_cast<float>(col) * kSpacing };
						const bool ridge{ z >= kRidgeZ0 && z <= kRidgeZ1 };
						heights[static_cast<size_t>(row) * kGrid + col] = ridge
							? static_cast<uint16_t>(std::lround(kRidgeHeight / kHeightScale * 65535.0f)) : 0;
						if (withHole && ridge && x >= holeX0 && x <= holeX1)
						{
							materials[static_cast<size_t>(row) * kGrid + col] = 255;
						}
					}
				}
				nodes.clear();
				nodeHeights.clear();
				nodeMaterials.clear();
				// ノード数を先に決めて vector を確保(Span が指す先を動かさない)。
				uint32_t total{ 0 };
				for (uint32_t lod{ 0 }; lod < kLodCount; ++lod) { total += GridW(lod) * GridW(lod); }
				nodeHeights.resize(total);
				nodeMaterials.resize(total);
				nodes.resize(total);
				for (uint32_t lod{ kLodCount }; lod-- > 0;)
				{
					const uint32_t stride{ 1u << lod };
					for (uint32_t gz{ 0 }; gz < GridW(lod); ++gz)
					{
						for (uint32_t gx{ 0 }; gx < GridW(lod); ++gx)
						{
							const uint32_t index{ LodBase(lod) + gz * GridW(lod) + gx };
							std::vector<uint16_t>& h{ nodeHeights[index] };
							std::vector<uint8_t>& m{ nodeMaterials[index] };
							h.resize(static_cast<size_t>(kN) * kN);
							m.resize(static_cast<size_t>(kN) * kN);
							uint16_t mn{ 0xFFFF }, mx{ 0 };
							for (uint32_t j{ 0 }; j < kN; ++j)
							{
								for (uint32_t i{ 0 }; i < kN; ++i)
								{
									const uint32_t col{ (std::min)(gx * kQ * stride + i * stride, kGrid - 1) };
									const uint32_t row{ (std::min)(gz * kQ * stride + j * stride, kGrid - 1) };
									const uint16_t v{ heights[static_cast<size_t>(row) * kGrid + col] };
									h[j * kN + i] = v;
									m[j * kN + i] = materials[static_cast<size_t>(row) * kGrid + col];
									mn = (std::min)(mn, v);
									mx = (std::max)(mx, v);
								}
							}
							TerrainNodeDesc& desc{ nodes[index] };
							desc.lod = lod;
							desc.gridX = static_cast<int32_t>(gx);
							desc.gridZ = static_cast<int32_t>(gz);
							desc.minHeight = static_cast<float>(mn) / 65535.0f * kHeightScale;
							desc.maxHeight = static_cast<float>(mx) / 65535.0f * kHeightScale;
							desc.childBase = lod == 0 ? kTerrainRenderInvalidNode : LodBase(lod - 1) + (gz * 2) * GridW(lod - 1) + gx * 2;
							desc.heights = Span<const uint16_t>{ h.data(), h.size() };
							desc.materialIds = withHole ? Span<const uint8_t>{ m.data(), m.size() } : Span<const uint8_t>{};
						}
					}
				}
				view = TerrainRenderView{};
				view.sampleSpacing = kSpacing;
				view.heightOffset = 0.0f;
				view.heightScale = kHeightScale;
				view.sectorsX = kSectors;
				view.sectorsZ = kSectors;
				view.lodCount = kLodCount;
				view.rootCount = 1;
				view.nodes = Span<const TerrainNodeDesc>{ nodes.data(), nodes.size() };
			}
		};

		/** XZ 平面の板(法線 +Y)。中心 (cx, y, cz)、一辺 size。 */
		[[nodiscard]] RenderMeshData MakeGroundPlane(const float cx, const float y, const float cz, const float size)
		{
			constexpr uint32_t kCells{ 4 };
			RenderMeshData mesh{};
			for (uint32_t j{ 0 }; j <= kCells; ++j)
			{
				for (uint32_t i{ 0 }; i <= kCells; ++i)
				{
					StaticMeshVertex v{};
					v.position[0] = cx - 0.5f * size + size * static_cast<float>(i) / kCells;
					v.position[1] = y;
					v.position[2] = cz - 0.5f * size + size * static_cast<float>(j) / kCells;
					v.normal[1] = 1.0f;
					v.uv[0] = static_cast<float>(i) / kCells;
					v.uv[1] = static_cast<float>(j) / kCells;
					mesh.vertices.push_back(v);
				}
			}
			for (uint32_t j{ 0 }; j < kCells; ++j)
			{
				for (uint32_t i{ 0 }; i < kCells; ++i)
				{
					const uint32_t i0{ j * (kCells + 1) + i };
					const uint32_t i1{ i0 + 1 };
					const uint32_t i2{ i0 + kCells + 1 };
					const uint32_t i3{ i2 + 1 };
					mesh.indices.insert(mesh.indices.end(), { i0, i2, i1, i1, i2, i3 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ cx - 0.5f * size, y - 0.1f, cz - 0.5f * size };
			mesh.boundsMax = Vector3f{ cx + 0.5f * size, y + 0.1f, cz + 0.5f * size };
			return mesh;
		}

		[[nodiscard]] PostProcessSnapshot MakeManualExposure(const float ev100)
		{
			PostProcessSnapshot postProcess{};
			(void)postProcess.Edit<ExposureParams>([ev100](ExposureParams& exposure)
			{
				exposure.mode = ExposureMode::Manual;
				exposure.manualEV100 = ev100;
			});
			return postProcess;
		}

		/** camera から target を見る(上 = +Y)。画面中央 = target。 */
		[[nodiscard]] PipelineCaptureDesc MakeLookAt(const Vector3f& camera, const Vector3f& target, const PostProcessSnapshot& postProcess,
			const float fovYRadians, const uint32_t size = 32)
		{
			PipelineCaptureDesc desc{};
			desc.width = size;
			desc.height = size;
			// カメラは -Z を見る規約。FromLookRotation は +Z を forward に寄せるので、視線の逆(カメラ → target の反対)を渡す。
			const Vector3f back{ (camera - target).NormalizedUnsafe() };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromLookRotation(back, Vector3f{ 0.0f, 1.0f, 0.0f }), camera) };
			desc.worldToView = cameraToWorld.InverseFast();
			desc.viewToClip = Matrix44f::PerspectiveInfiniteReverseRh(fovYRadians, 1.0f, 0.1f);
			desc.cameraWs = camera;
			desc.postProcess = &postProcess;
			desc.timeSeconds = 1.0;
			return desc;
		}

		/** 中央 8×8 画素の平均輝度(BGRA8 の RGB 平均)。 */
		[[nodiscard]] double CenterMean(const PipelineCapture& capture)
		{
			double sum{ 0.0 };
			uint32_t count{ 0 };
			const uint32_t x0{ capture.width / 2 - 4 }, y0{ capture.height / 2 - 4 };
			for (uint32_t y{ y0 }; y < y0 + 8; ++y)
			{
				for (uint32_t x{ x0 }; x < x0 + 8; ++x)
				{
					const size_t i{ (static_cast<size_t>(y) * capture.width + x) * 4 };
					sum += (capture.bgra[i] + capture.bgra[i + 1] + capture.bgra[i + 2]) / 3.0;
					++count;
				}
			}
			return sum / static_cast<double>(count);
		}

		/** 共通セットアップ: デバイス(Full)/ system / scene / 決定性 CVar / 太陽 / 既定マテリアルの板。 */
		class FarShadowScene final
		{
		public:
			explicit FarShadowScene(const Vector3f& sunDirection)
				: _device{ rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) }
			{
				if (!_device) { return; }
				_system = std::make_unique<RenderSystem>(std::move(_device));
				_scene = std::make_unique<RenderScene>(*_system);
				_pool = std::make_unique<RenderGraphResourcePool>(_system->GetDevice());
				(void)_cvars.Set(u8"r.AA", u8"0");
				(void)_cvars.Set(u8"r.SSR", u8"0");
				(void)_cvars.Set(u8"r.SSAO.Quality", u8"0");
				(void)_cvars.Set(u8"r.VolumetricClouds", u8"0");
				(void)_cvars.Set(u8"r.VolumetricFog", u8"0");
				(void)_cvars.Set(u8"r.AutoExposure", u8"0");
				(void)_cvars.Set(u8"r.Bloom", u8"0");
				(void)_cvars.Set(u8"r.VisBuffer.Occlusion", u8"0");
				_sun.intensity = 2.0f; // 手動露出 EV100 12 で日向の板が 8bit で飽和しない強さ(飽和すると差が測れない)
				_sun.direction[0] = sunDirection.GetX();
				_sun.direction[1] = sunDirection.GetY();
				_sun.direction[2] = sunDirection.GetZ();
				_sunHandle = _scene->GetDirectionalLightFeature().AcquireLight(_sun, true);
				_materialShaders = std::make_unique<MaterialShaderCache>(_system->GetDevice(), _system->GetShaderLibrary());
				GpuMaterial material{};
				material.baseColor[0] = material.baseColor[1] = material.baseColor[2] = 0.8f;
				material.baseColor[3] = 1.0f;
				material.roughness = 0.9f;
				_binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				_binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				_binding.rtDefaultMaterialLayout = true;
				_binding.paramOffset = _scene->GetMaterialSystem().RegisterBlock(Span<const std::byte>{
					reinterpret_cast<const std::byte*>(&material), sizeof(material) });
				_postProcess = MakeManualExposure(12.0f);
			}
			~FarShadowScene()
			{
				if (_system) { _system->GetDevice().WaitIdle(); }
				_planes.clear(); // device より先に GPU 実体を返す
				_terrainResource.reset();
			}
			[[nodiscard]] bool Valid() const { return _system != nullptr; }
			RenderSystem& System() { return *_system; }
			RenderScene& Scene() { return *_scene; }
			RenderGraphResourcePool& Pool() { return *_pool; }
			ScopedCVars& CVars() { return _cvars; }
			const PostProcessSnapshot& PostProcess() const { return _postProcess; }
			/** 太陽の影の範囲(場面の値 = ライトが持つ)を置き換える。 */
			void SetSunShadow(const DirectionalLightShadowSettings& shadow)
			{
				_scene->GetDirectionalLightFeature().UpdateLight(_sunHandle, _sun, true, shadow);
			}

			void AddTerrain(TestTerrain& terrain)
			{
				_terrainResource = TerrainRenderResource::Create(_system->GetDevice(), _system->GetUploads(), _system->GetMaterialSystem(), terrain.view);
				ASSERT_NE(_terrainResource, nullptr);
				(void)_scene->GetTerrainFeature().Acquire(*_terrainResource, Matrix44f::Identity, 1, 1.0f);
			}
			void AddPlane(const float cx, const float y, const float cz, const float size)
			{
				RenderMeshData mesh{ MakeGroundPlane(cx, y, cz, size) };
				BuildMeshlets(mesh);
				_planes.push_back(std::make_unique<StaticMeshRenderResource>(
					StaticMeshRenderResource::Create(_system->GetDevice(), _system->GetUploads(), mesh, u8"FarShadowPlane")));
				(void)_scene->GetMeshFeature().AcquireMesh(*_planes.back(), { _binding }, Matrix44f::Identity);
			}
			/** fovDeg: 板が中央 8×8 画素(画面の 1/4)に収まる画角を選ぶ(既定 15° = 500m 先の 60m 板向け)。 */
			[[nodiscard]] PipelineCapture Capture(const Vector3f& camera, const Vector3f& target, const float fovDeg = 15.0f, const uint32_t frames = 2,
				const uint32_t size = 32)
			{
				const PipelineCaptureDesc desc{ MakeLookAt(camera, target, _postProcess, Math::DegreesToRadians(fovDeg), size) };
				return CapturePipelineFrames(*_system, *_scene, *_pool, desc, frames, _frameCounter);
			}
			[[nodiscard]] std::vector<String> DrainValidation() { return _system->GetDevice().DrainValidationMessages(); }

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderSystem> _system{};
			std::unique_ptr<RenderScene> _scene{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			ScopedCVars _cvars{};
			GpuDirectionalLight _sun{};
			DirectionalLightHandle _sunHandle{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			MeshMaterialBinding _binding{};
			PostProcessSnapshot _postProcess{};
			std::unique_ptr<TerrainRenderResource> _terrainResource{};
			std::vector<std::unique_ptr<StaticMeshRenderResource>> _planes{};
			uint64_t _frameCounter{ 0 };
		};

		void ExpectNoValidationErrors(FarShadowScene& scene)
		{
			for (const String& message : scene.DrainValidation())
			{
				const char* text{ reinterpret_cast<const char*>(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) { continue; }
				ADD_FAILURE() << text;
			}
		}

		/** 太陽: 高度 elevationDeg、光は +Z(toPositiveZ)または -Z へ進む。 */
		[[nodiscard]] Vector3f SunDirection(const float elevationDeg, const bool toPositiveZ)
		{
			const float e{ Math::DegreesToRadians(elevationDeg) };
			return Vector3f{ 0.0f, -std::sin(e), toPositiveZ ? std::cos(e) : -std::cos(e) };
		}
	}

	// 稜線の影が CSM(60m)の外(カメラから 500m)の板に落ちる。Far OFF では落ちない(従来どおり)。太陽側の板は ON/OFF で変わらない。
	TEST(FarShadowTest, RidgeShadowsReceiverBeyondCsmRange)
	{
		FarShadowScene scene{ SunDirection(20.0f, false) }; // 光は -Z へ = 影は稜線の -Z 側(z < 200)に伸びる(300 / tan20° ≈ 824m)
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		TestTerrain terrain{};
		terrain.Build(false);
		scene.AddTerrain(terrain);
		scene.AddPlane(256.0f, 2.0f, 100.0f, 60.0f); // 影側(z=100)
		scene.AddPlane(256.0f, 2.0f, 400.0f, 60.0f); // 太陽側(z=400。稜線の +Z = 光源側なので影は来ない)
		const Vector3f cameraShadow{ 256.0f, 150.0f, -400.0f };  // 影側(稜線の -Z 側)から板まで 500m。稜線を挟まない
		const Vector3f cameraLit{ 256.0f, 120.0f, 900.0f };      // 太陽側の板まで 500m
		const Vector3f targetShadow{ 256.0f, 2.0f, 100.0f };
		const Vector3f targetLit{ 256.0f, 2.0f, 400.0f };

		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		const double shadowOn{ CenterMean(scene.Capture(cameraShadow, targetShadow)) };
		const double litOn{ CenterMean(scene.Capture(cameraLit, targetLit)) };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"0"));
		const double shadowOff{ CenterMean(scene.Capture(cameraShadow, targetShadow)) };
		const double litOff{ CenterMean(scene.Capture(cameraLit, targetLit)) };

		EXPECT_GT(shadowOff, 60.0) << "Far OFF では近景 CSM の外 = 影なしで明るいはず";
		EXPECT_LT(shadowOn, shadowOff * 0.5) << "Far ON で稜線の影が落ちていない(ON " << shadowOn << " / OFF " << shadowOff << ")";
		EXPECT_NEAR(litOn, litOff, 4.0) << "太陽側の板は Far の有無で変わらないはず";
		ExpectNoValidationErrors(scene);
	}

	// 受光箱(FarDistance=150 → カメラ ±150m)の外にある稜線が、箱の中の板へ影を落とす(キャスタ収集の太陽側延長)。
	// 延長を 0 にすると落ちない = このテストが収集範囲の欠落を検出することの対照。
	TEST(FarShadowTest, CasterOutsideReceiverBoxStillCastsIntoBox)
	{
		FarShadowScene scene{ SunDirection(20.0f, true) }; // 光は +Z へ = 影は稜線の +Z 側(z > 260)へ 824m
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		TestTerrain terrain{};
		terrain.Build(false);
		scene.AddTerrain(terrain);
		scene.AddPlane(256.0f, 2.0f, 700.0f, 60.0f); // 稜線から 440m 先。箱(カメラ z=800 ± 150 = [650, 950])の中、稜線は箱の外
		const Vector3f camera{ 256.0f, 60.0f, 800.0f };
		const Vector3f target{ 256.0f, 2.0f, 700.0f }; // 100m 先(CSM 60m の外)

		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		DirectionalLightShadowSettings shadow{};
		shadow.farDistance = 150.0f;
		scene.SetSunShadow(shadow);
		const double withReach{ CenterMean(scene.Capture(camera, target)) };
		shadow.farCasterReach = 0.0f;
		scene.SetSunShadow(shadow);
		const double noReach{ CenterMean(scene.Capture(camera, target)) };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"0"));
		const double off{ CenterMean(scene.Capture(camera, target)) };

		EXPECT_GT(off, 60.0);
		EXPECT_LT(withReach, off * 0.5) << "箱外の稜線の影が箱内へ落ちていない(ON " << withReach << " / OFF " << off << ")";
		EXPECT_NEAR(noReach, off, 4.0) << "延長 0 では箱外の稜線は描かれないはず(対照)";
		ExpectNoValidationErrors(scene);
	}

	// 穴(MaterialID 255)は光を通す: 穴の光線下流側の板は日向。穴の無い稜線(対照)では影。
	TEST(FarShadowTest, HoleInRidgeLetsLightThrough)
	{
		FarShadowScene scene{ SunDirection(20.0f, false) };
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		TestTerrain terrain{};
		terrain.Build(true, 200.0f, 320.0f); // x∈[200,320] の稜線に穴
		scene.AddTerrain(terrain);
		scene.AddPlane(260.0f, 2.0f, 100.0f, 40.0f); // 穴の下流(x=260)
		scene.AddPlane(420.0f, 2.0f, 100.0f, 40.0f); // 穴の無い稜線の下流(x=420。対照 = 影)
		const Vector3f cameraHole{ 260.0f, 150.0f, -400.0f };  // 影側から見る(稜線を挟まない)
		const Vector3f cameraSolid{ 420.0f, 150.0f, -400.0f };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		const double throughHole{ CenterMean(scene.Capture(cameraHole, Vector3f{ 260.0f, 2.0f, 100.0f })) };
		const double behindSolid{ CenterMean(scene.Capture(cameraSolid, Vector3f{ 420.0f, 2.0f, 100.0f })) };
		EXPECT_LT(behindSolid, throughHole * 0.5) << "穴の無い稜線の下流は影(" << behindSolid << ")、穴の下流は日向(" << throughHole << ")のはず";
		ExpectNoValidationErrors(scene);
	}

	// 近景 CSM(60m)→ 遠景の受け渡し: 稜線の影の中に 40m〜120m の長い板を置く。Far ON では板の近い半分と遠い半分が同じ暗さ
	// (従来の 54m からの直線距離フェードで一度明るくなってから遠景の影が戻る、が起きない)。Far OFF では遠い半分が明るい(対照)。
	TEST(FarShadowTest, HandoffAcrossCsmBoundaryHasNoGap)
	{
		FarShadowScene scene{ SunDirection(20.0f, false) };
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		TestTerrain terrain{};
		terrain.Build(false);
		scene.AddTerrain(terrain);
		// 影側(z < 200)に z 方向 100m の板。カメラ (256, 30, 180) から z=140(40m 先)〜 z=40(140m 先)。
		scene.AddPlane(256.0f, 2.0f, 90.0f, 100.0f);
		const Vector3f camera{ 256.0f, 30.0f, 180.0f };
		// 近い半分(z≈115 = 65m 先 = CSM の縁)と遠い半分(z≈65 = 115m 先 = 遠景)を別々に見る。
		const Vector3f nearTarget{ 256.0f, 2.0f, 115.0f };
		const Vector3f farTarget{ 256.0f, 2.0f, 65.0f };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		const double nearOn{ CenterMean(scene.Capture(camera, nearTarget)) };
		const double farOn{ CenterMean(scene.Capture(camera, farTarget)) };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"0"));
		const double nearOff{ CenterMean(scene.Capture(camera, nearTarget)) };
		const double farOff{ CenterMean(scene.Capture(camera, farTarget)) };
		EXPECT_GT(farOff, 60.0) << "Far OFF: 遠い半分は CSM の外で明るいはず";
		EXPECT_LT(farOn, farOff * 0.5) << "Far ON: 遠い半分も影のはず";
		EXPECT_NEAR(nearOn, farOn, 12.0) << "Far ON: 近景の縁と遠景の暗さが揃うはず(受け渡しの隙間)";
		(void)nearOff;
		ExpectNoValidationErrors(scene);
	}

	// 末端フェード(受光箱の半径 R の 90%〜100% で 1.0 へ): 一定遮蔽の板を 0.70R(全影の基準)/ 0.88R / 0.95R / 1.01R に置く。
	// 帯の開始(0.88R はまだ全影。板の奥行き ±3m が帯に掛からない位置)と終了(1.01R は日向)を固定し、中点はその間にあること
	// (段差でない)を見る。**曲線の形(線形か)は検証しない**: 8bit 出力はトーンマップで非線形に写るので、係数 0.5 の点が
	// 中点に来ない(実測では 0.95R が日向側の 9 割)。線形性を見るなら HDR の読み戻しが要る(未対応)。
	TEST(FarShadowTest, EndFadeIsLinearOverLastTenPercent)
	{
		FarShadowScene scene{ SunDirection(20.0f, false) };
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		TestTerrain terrain{};
		terrain.Build(false);
		scene.AddTerrain(terrain);
		constexpr float kR{ 300.0f };
		// カメラは高く(斜めの潰れを減らす)。影は z < 200 の全域(稜線 300m × 太陽 20° = 824m 届く)。
		const Vector3f camera{ 256.0f, 300.0f, -400.0f };
		// 3 枚の板を x に 200m ずつ離し(狭い画角では隣が見えない)、カメラからの**水平距離**が 0.90R / 0.95R / 1.00R になる z に置く。
		const float fractions[4]{ 0.70f, 0.88f, 0.95f, 1.01f };
		const float xs[4]{ 136.0f, 196.0f, 316.0f, 376.0f }; // 横オフセット ±60 / ±120m(距離より小さく、4° の画角では隣が見えない)
		Vector3f targets[4]{};
		for (uint32_t i{ 0 }; i < 4; ++i)
		{
			const float d{ fractions[i] * kR };
			const float dx{ xs[i] - camera.GetX() };
			const float dz{ std::sqrt(d * d - dx * dx) };
			targets[i] = Vector3f{ xs[i], 2.0f, camera.GetZ() + dz };
			scene.AddPlane(targets[i].GetX(), 2.0f, targets[i].GetZ(), 12.0f);
		}
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		DirectionalLightShadowSettings shadow{};
		shadow.farDistance = 300.0f;
		scene.SetSunShadow(shadow);
		double on[4]{};
		for (uint32_t i{ 0 }; i < 4; ++i) { on[i] = CenterMean(scene.Capture(camera, targets[i], 4.0f)); }
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"0"));
		const double lit{ CenterMean(scene.Capture(camera, targets[1], 4.0f)) };

		EXPECT_GT(lit, 60.0) << "Far OFF は日向(" << lit << ")";
		EXPECT_LT(on[0], lit * 0.25) << "0.70R は全影の基準(" << on[0] << " / lit " << lit << ")";
		EXPECT_NEAR(on[1], on[0], 6.0) << "0.88R はまだ全影のはず(帯が 0.90R より手前から始まっている)";
		EXPECT_NEAR(on[3], lit, 6.0) << "1.01R は日向へ戻っているはず(帯が R を越えている)";
		const double range{ on[3] - on[0] };
		EXPECT_GT(on[2], on[0] + 0.05 * range) << "0.95R は全影でないはず(段差)";
		EXPECT_LT(on[2], on[3] - 0.05 * range) << "0.95R は日向でないはず(段差)";
		ExpectNoValidationErrors(scene);
	}

	// 地形の無いシーンでは Far ON/OFF で絵がバイト一致(受光面はカメラから 40m 以内 = 近景末端フェード 54m の内側)。
	TEST(FarShadowTest, NoTerrainIsByteIdenticalWithFarOnAndOff)
	{
		FarShadowScene scene{ SunDirection(45.0f, false) };
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		scene.AddPlane(0.0f, 0.0f, 0.0f, 20.0f);
		const Vector3f camera{ 0.0f, 20.0f, 30.0f }; // 板まで約 36m
		const Vector3f target{ 0.0f, 0.0f, 0.0f };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		const PipelineCapture on{ scene.Capture(camera, target) };
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"0"));
		const PipelineCapture off{ scene.Capture(camera, target) };
		ASSERT_EQ(on.bgra.size(), off.bgra.size());
		EXPECT_TRUE(on.bgra == off.bgra) << "地形なしでは遠景影の有無で絵が変わらないはず";
		ExpectNoValidationErrors(scene);
	}

	namespace
	{
		/** 行ごとの「日向」画素の割合(輝度が dark と lit の中点より明るい画素)。 */
		[[nodiscard]] std::vector<double> LitFractionPerRow(const PipelineCapture& capture, const double dark, const double lit)
		{
			const double threshold{ 0.5 * (dark + lit) };
			std::vector<double> fractions(capture.height, 0.0);
			for (uint32_t y{ 0 }; y < capture.height; ++y)
			{
				uint32_t litCount{ 0 };
				for (uint32_t x{ 0 }; x < capture.width; ++x)
				{
					const size_t i{ (static_cast<size_t>(y) * capture.width + x) * 4 };
					const double luma{ (capture.bgra[i] + capture.bgra[i + 1] + capture.bgra[i + 2]) / 3.0 };
					litCount += luma > threshold ? 1u : 0u;
				}
				fractions[y] = static_cast<double>(litCount) / static_cast<double>(capture.width);
			}
			return fractions;
		}

		[[nodiscard]] double RowsMean(const PipelineCapture& capture, const uint32_t row0, const uint32_t row1)
		{
			double sum{ 0.0 };
			for (uint32_t y{ row0 }; y < row1; ++y)
			{
				for (uint32_t x{ 0 }; x < capture.width; ++x)
				{
					const size_t i{ (static_cast<size_t>(y) * capture.width + x) * 4 };
					sum += (capture.bgra[i] + capture.bgra[i + 1] + capture.bgra[i + 2]) / 3.0;
				}
			}
			return sum / static_cast<double>((row1 - row0) * capture.width);
		}

		struct BandProfile final
		{
			uint32_t partialRows{ 0 };     // 日向の割合が 15〜85% の行(ディザの帯)
			int32_t firstLitRowFromBottom{ -1 }; // 下(手前)から見て最初に 15% 以上が日向になる行
		};

		/**
		* 屋根(メッシュ)の影の下の受光面を、手前(画面下)から奥へ見る。屋根の影は近景カスケードにだけある(遠景は地形だけ)
		* = 画素が近景を引けば影、遠景を引けば日向。最終段の末尾 20% の帯では IGN で確率的に遠景へ昇格するので、
		* 行(= ビュー深度)ごとの日向の割合が 0 → 1 へ段階的に上がる。分割の外は遠景を直接引くので日向。
		*/
		[[nodiscard]] BandProfile CaptureBandProfile(FarShadowScene& scene, const float baseY)
		{
			constexpr uint32_t kSize{ 256 };
			const Vector3f camera{ 256.0f, baseY + 12.0f, 20.0f };
			const Vector3f target{ 256.0f, baseY, 57.0f }; // 画面中央 ≒ 37m 先(帯のあたり)
			const PipelineCapture capture{ scene.Capture(camera, target, 30.0f, 2, kSize) };
			// 参照: 画面最下部(手前 18m 前後 = 影)と、中央より上(70m 以遠 = 分割の外 = 日向)。
			const double dark{ RowsMean(capture, kSize - 12, kSize) };
			const double lit{ RowsMean(capture, 40, 56) };
			BandProfile profile{};
			if (!(lit > dark + 10.0))
			{
				ADD_FAILURE() << "前提: 影と日向の明るさの差が無い(dark " << dark << " / lit " << lit << ")";
				return profile;
			}
			const std::vector<double> fractions{ LitFractionPerRow(capture, dark, lit) };
			for (uint32_t y{ kSize - 1 }; y >= 60; --y)
			{
				const double f{ fractions[y] };
				if (f >= 0.15 && f <= 0.85) { ++profile.partialRows; }
				if (profile.firstLitRowFromBottom < 0 && f >= 0.15) { profile.firstLitRowFromBottom = static_cast<int32_t>(kSize - 1 - y); }
			}
			return profile;
		}
	}

	// 最終段 → 遠景の昇格帯(DistantShadows.md §検証の「最終段 → 遠景の昇格」)と、深度範囲外の受光面の戻し。
	//   地面の受光面: 遠景が被覆する = 帯の中は IGN で確率昇格 → 日向の割合が段階的に上がる行が複数ある。
	//   高い受光面(遠景の深度範囲より上): 遠景の深度範囲外 = 被覆なしとして近景へ戻す → 帯の中も影のまま、
	//   分割の外(遠景を直接引いて被覆なし = 1.0)で段差になる。戻しを外すと高い受光面でも帯で日向が混ざる = 落ちる。
	TEST(FarShadowTest, LastCascadePromotesToFarInBandAndFallsBackOutsideFarDepthRange)
	{
		// 太陽はほぼ真上(85°。光は +Z へ傾く = 稜線の影は z > 260 で受光面に掛からない)。真上に近いと、高い受光面がライト空間の
		// XY でずれない(高さ × cos(高度) = 700m で 61m)= XY は遠景の被覆内のまま、深度だけが範囲外になる。
		FarShadowScene scene{ SunDirection(85.0f, true) };
		if (!scene.Valid()) { GTEST_SKIP() << "RHI デバイスを生成できません。"; }
		TestTerrain terrain{};
		terrain.Build(false);
		scene.AddTerrain(terrain);
		// 地面の組(受光面 y=0.2・屋根 y=25)と、高い組(+700m)。遠景の深度範囲は受光箱(カメラ中心・半径 FarDistance)の 8 隅で
		// 決まる。上面は地形の最高 300m + ReceiverHeight 300m = 600m、太陽が傾くと箱の太陽側の隅がライト空間で「上」に来るが、
		// 85° / FarDistance 300 ではその上乗せは約 30m = 上端およそ 630m。700m は深度だけ範囲外。
		scene.AddPlane(256.0f, 0.2f, 120.0f, 260.0f);
		scene.AddPlane(256.0f, 25.0f, 110.0f, 300.0f);
		constexpr float kHigh{ 700.0f };
		scene.AddPlane(256.0f, kHigh + 0.2f, 120.0f, 260.0f);
		scene.AddPlane(256.0f, kHigh + 25.0f, 110.0f, 300.0f);
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.Far", u8"1"));
		ASSERT_TRUE(scene.CVars().Set(u8"r.Shadow.SDSM", u8"0"));       // 分割を固定(深度で動かさない)
		DirectionalLightShadowSettings shadow{};
		shadow.distance = 40.0f;
		shadow.farDistance = 300.0f;
		scene.SetSunShadow(shadow);

		const BandProfile ground{ CaptureBandProfile(scene, 0.0f) };
		const BandProfile high{ CaptureBandProfile(scene, kHigh) };
		EXPECT_GE(ground.partialRows, 3u) << "地面: 帯の中で遠景への確率昇格が起きていない(段差になっている)";
		EXPECT_LE(high.partialRows, 1u) << "高い受光面: 遠景の深度範囲外なのに帯で遠景へ昇格している(近景へ戻していない)";
		ASSERT_GE(ground.firstLitRowFromBottom, 0);
		ASSERT_GE(high.firstLitRowFromBottom, 0);
		EXPECT_GT(high.firstLitRowFromBottom, ground.firstLitRowFromBottom + 2)
			<< "高い受光面の影は帯を越えて分割の端まで続くはず(帯の始まりで日向が混ざり始めている)";
		ExpectNoValidationErrors(scene);
	}
}
