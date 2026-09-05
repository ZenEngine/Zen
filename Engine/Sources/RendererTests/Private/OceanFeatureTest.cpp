#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Math/Frustum.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>
#include <cstring>
#include <memory>

// OceanFeature を実 GPU で回す(Docs/Design/Ocean.md §5): 1 世界 1 個 / cut が予算内 / FFT + 全ノード頂点生成の
// グラフが検証エラーなしに実行される / 解像度切替で SRV 世代が進む。
namespace zen::test
{
	namespace
	{
		class OceanFeatureTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_materials = std::make_unique<MaterialSystem>(*_device);
				_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
				_meshFeature = std::make_unique<MeshFeature>(*_device);
				_meshFeature->SetMaterialSystem(_materials.get());
				_ocean = std::make_unique<OceanFeature>(*_device, *_uploads, *_shaders, *_psoCache, *_materialShaders, *_materials, *_meshFeature);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_ocean.reset();
				_meshFeature.reset();
				_materialShaders.reset();
				_materials.reset();
				_uploads.reset();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			void RunFrame(const uint64_t frame, const Vector3f& camera, const Frustum* frustum = nullptr)
			{
				_ocean->SetCameraHint(camera);
				if (frustum != nullptr)
				{
					_ocean->AddViewFrustum(frame, *frustum);
				}
				_ocean->UpdateLod(frame);
				_uploads->Flush(); // ヘッダ / パラメータ
				RenderGraph graph{ *_device, *_pool };
				_materials->Flush(graph);
				_ocean->AddPasses(graph, frame, static_cast<float>(frame) * 0.016f);
				_uploads->Flush();
				graph.Compile();
				graph.Execute();
				_device->WaitIdle();
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<MaterialSystem> _materials{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::unique_ptr<MeshFeature> _meshFeature{};
			std::unique_ptr<OceanFeature> _ocean{};
		};
	}

	TEST_F(OceanFeatureTest, SingleInstancePerWorld)
	{
		OceanSettings settings{};
		const OceanHandle first{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(_ocean->GetInstance(first), nullptr);
		const OceanHandle second{ _ocean->Acquire(settings, Matrix44f::Identity, 2) };
		EXPECT_EQ(_ocean->GetInstance(second), nullptr);
		_ocean->Release(first);
		EXPECT_TRUE(_ocean->IsEmpty());
	}

	TEST_F(OceanFeatureTest, FramesRunWithinBudgetAndRegenerateEveryFrame)
	{
		OceanSettings settings{};
		settings.simulation.spectrum.resolution = 128; // テストは軽く
		const OceanHandle handle{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(_ocean->GetInstance(handle), nullptr);

		RunFrame(1, Vector3f{ 10.0f, 5.0f, 10.0f });
		const uint32_t count1{ _ocean->ActiveNodeCount() };
		EXPECT_GT(count1, 0u);
		EXPECT_LE(count1, OceanFeature::kMaxActiveNodes);
		EXPECT_EQ(_ocean->GetInstance(handle)->active.size(), count1);

		// 同一 frameIndex の再呼び出しは no-op(単調フレーム契約)。
		_ocean->SetCameraHint(Vector3f{ 5000.0f, 5.0f, 5000.0f });
		_ocean->UpdateLod(1);
		EXPECT_EQ(_ocean->ActiveNodeCount(), count1);

		// カメラを遠くへ = root のみ(9 ノード)。
		RunFrame(2, Vector3f{ 0.0f, 50000.0f, 0.0f });
		EXPECT_EQ(_ocean->ActiveNodeCount(), 9u);

		// 解像度切替 → テクスチャ世代が進み、次フレームも動く。
		const uint32_t generation{ _ocean->Simulation().TextureGeneration() };
		settings.simulation.spectrum.resolution = 256;
		_ocean->SetSettings(handle, settings);
		EXPECT_EQ(_ocean->Simulation().TextureGeneration(), generation + 1);
		RunFrame(3, Vector3f{ 10.0f, 5.0f, 10.0f });
		EXPECT_GT(_ocean->ActiveNodeCount(), 0u);

		_ocean->Release(handle);
		EXPECT_EQ(_ocean->ActiveNodeCount(), 0u);
	}

	TEST_F(OceanFeatureTest, VertexGenerationIsCulledByViewFrustumAndFarLodInterval)
	{
		// GPU 予算(Ocean.md §5): 頂点生成は (a) 登録 view の錐台の外を省く、(b) 遠景 LOD を品質に応じて間引く。
		// 錐台未登録のフレームは全生成(従来互換)。カリングは今+前フレームの union なので、錐台を初めて登録した
		// フレームでは「前フレーム = 空」= 今フレームの錐台だけで判定される。
		OceanSettings settings{};
		settings.simulation.spectrum.resolution = 128;
		const OceanHandle handle{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(_ocean->GetInstance(handle), nullptr);
		const Vector3f camera{ 10.0f, 5.0f, 10.0f };

		RunFrame(1, camera); // 錐台なし = 全生成(初回書き込み)
		const uint32_t active{ _ocean->ActiveNodeCount() };
		EXPECT_EQ(_ocean->GeneratedNodeCount(), active);

		RunFrame(2, camera); // 錐台なし・High = 毎フレーム全生成
		EXPECT_EQ(_ocean->GeneratedNodeCount(), active);

		// カメラ位置から -Z を見る 60° の透視錐台(view = 平行移動のみ)。カメラ後方(+Z 側)のノードが落ちる。
		const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ -camera.GetX(), -camera.GetY(), -camera.GetZ() }) };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0472f, 16.0f / 9.0f, 0.1f) };
		const Frustum frustum{ Frustum::FromViewProjection<DepthConvention::Reversed>(viewToClip * worldToView) };
		RunFrame(3, camera, &frustum);
		const uint32_t culled{ _ocean->GeneratedNodeCount() };
		EXPECT_GT(culled, 0u);
		EXPECT_LT(culled, active * 3u / 4u) << "60° の錐台で 4 分の 1 以上は落ちるはず(active=" << active << ")";
		EXPECT_EQ(_ocean->ActiveNodeCount(), active) << "カリングは cut(描画ノード)を変えない";

		// Low 品質: 遠景 LOD ≥ kFarUpdateLod は 4 フレームに 1 回。錐台なしで 4 フレーム回した合計 < 4 × active。
		_ocean->SetQuality(0);
		EXPECT_EQ(_ocean->Quality(), 0u);
		uint32_t generatedSum{ 0 };
		for (uint64_t frame = 10; frame < 14; ++frame)
		{
			RunFrame(frame, camera);
			generatedSum += _ocean->GeneratedNodeCount();
		}
		const uint32_t activeLow{ _ocean->ActiveNodeCount() };
		EXPECT_LT(generatedSum, activeLow * 4u);
		EXPECT_GE(generatedSum, activeLow) << "4 フレームで各ノードは少なくとも 1 回生成される";
		_ocean->SetQuality(2);
		_ocean->Release(handle);
	}

	TEST_F(OceanFeatureTest, CameraJumpKeepsCutFullyResident)
	{
		// カメラ大移動 = cut 総入れ替え。旧ノードがスロットを掴んだまま新ノードを落とす退行(矩形の穴)を検出:
		// 各フレームの ActiveNodeCount が純関数 ComputeOceanCut の結果と一致すること。
		OceanSettings settings{};
		settings.simulation.spectrum.resolution = 128;
		const OceanHandle handle{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(_ocean->GetInstance(handle), nullptr);

		const auto expectMatchesPureCut{ [&](const Vector3f& camera) {
			OceanCutParams params{};
			params.lod0SizeMeters = _ocean->Simulation().Settings().spectrum.patchLength;
			params.lodCount = OceanFeature::kLodCount;
			params.lodDistanceScale = 1.0f;
			params.maxNodes = OceanFeature::kMaxActiveNodes;
			params.oceanY = 0.0f;
			params.heightBound = _ocean->Simulation().HeightBound();
			std::vector<OceanNodeKey> cut{};
			ComputeOceanCut(params, camera, cut);
			EXPECT_EQ(_ocean->ActiveNodeCount(), static_cast<uint32_t>(cut.size()));
		} };

		// 近距離(キー大)→ 反対側の近距離(キー小)→ 引き(粗い cut)を往復。
		const Vector3f positions[]{
			Vector3f{ 20000.0f, 5.0f, 20000.0f },
			Vector3f{ -20000.0f, 5.0f, -20000.0f },
			Vector3f{ 10.0f, 500.0f, 10.0f },
			Vector3f{ 10.0f, 5.0f, 10.0f },
		};
		uint64_t frame{ 1 };
		for (const Vector3f& camera : positions)
		{
			RunFrame(frame++, camera);
			expectMatchesPureCut(camera);
		}
		_ocean->Release(handle);
	}
}
