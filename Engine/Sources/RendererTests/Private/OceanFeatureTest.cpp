#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <algorithm>
#include <iterator>
#include <vector>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include "TestCVars.h"
#include <map>
#include <string>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Math/Frustum.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>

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

			void RunFrame(const uint64_t frame, const Vector3f& camera, const Frustum* frustum = nullptr,
				RenderGraphProfiler* profiler = nullptr)
			{
				if (profiler != nullptr)
				{
					_device->BeginFrame();
					profiler->BeginFrame(); // 前フレームの GPU タイムスタンプを回収
				}
				_ocean->SetCameraHint(camera);
				if (frustum != nullptr)
				{
					_ocean->AddViewFrustum(frame, *frustum);
				}
				_ocean->UpdateLod(frame);
				_uploads->Flush(); // ヘッダ / パラメータ
				RenderGraph graph{ *_device, *_pool, profiler };
				_materials->Flush(graph);
				_ocean->AddPasses(graph, frame, static_cast<float>(frame) * 0.016f);
				_uploads->Flush();
				graph.Compile();
				graph.Execute();
				_device->WaitIdle();
				if (profiler != nullptr)
				{
					_device->EndFrame();
				}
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

		// Low 品質: 遠景 LOD ≥ kFarUpdateLod は 4 フレームに 1 回(世代)。錐台は一度登録すると次の登録まで union に残るので
		// (実機は毎フレーム全 view が登録する)、ここも毎フレーム同じ錐台を登録して条件を揃える。4 フレームの合計は
		// 「錐台内ノード × 4」未満(遠景を飛ばす)かつ「錐台内ノード」以上(各ノードが少なくとも 1 回生成される)。
		_ocean->SetQuality(0);
		EXPECT_EQ(_ocean->Quality(), 0u);
		uint32_t generatedSum{ 0 };
		for (uint64_t frame = 10; frame < 14; ++frame)
		{
			RunFrame(frame, camera, &frustum);
			generatedSum += _ocean->GeneratedNodeCount();
		}
		EXPECT_LT(generatedSum, culled * 4u) << "遠景が 4 フレーム毎回生成されている";
		EXPECT_GE(generatedSum, culled) << "4 フレームで錐台内の各ノードは少なくとも 1 回生成される";
		_ocean->SetQuality(2);
		_ocean->Release(handle);
	}

	TEST_F(OceanFeatureTest, SharedBoundaryVerticesMatchBitwiseAcrossNodesAndFarEpochs)
	{
		// 共有境界の一致(Ocean.md §2 / OceanVertexGen.slang): 隣接ノード(同 LOD・1 段粗い辺・斜めに接する角)が共有する
		// 頂点は、VS と同じ float 演算(量子化復元 bias + s·step → ノード原点の平行移動)のワールド位置が**ビット一致**する。
		// High(毎フレーム全生成)と Low(遠景 = 世代単位・遠景接触頂点は凍結)の両方で、cut が変わるフレーム(新ノード
		// = 世代の前倒し)も含めて確かめる。patchLength に端数を持たせ、LOD0 辺長の格子整合(丸め)も通す。
		OceanSettings settings{};
		settings.simulation.spectrum.resolution = 128;
		settings.simulation.spectrum.patchLength = 250.3f;
		const OceanHandle handle{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(_ocean->GetInstance(handle), nullptr);

		const uint64_t bufferBytes{ 32u + static_cast<uint64_t>(OceanFeature::kNodeVertexCount) * 16u };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = bufferBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"OceanVertexReadback" }) };
		std::vector<uint8_t> bytes(static_cast<size_t>(bufferBytes));

		struct SharedVertex final
		{
			float position[3]{};
			size_t nodeIndex{ 0 };
		};
		const auto checkSharedVertices{ [&](const std::string& label) {
			const OceanInstance* instance{ _ocean->GetInstance(handle) };
			ASSERT_NE(instance, nullptr);
			const uint32_t quads{ OceanFeature::kNodeQuadsPerSide };
			const uint32_t patches{ OceanFeature::kNodePatchesPerSide };
			std::unordered_map<uint64_t, SharedVertex> seen{};
			uint32_t compared{ 0 };
			uint32_t mismatched{ 0 };
			float worstError{ 0.0f };
			for (size_t nodeIndex = 0; nodeIndex < instance->active.size(); ++nodeIndex)
			{
				const OceanActiveNode& node{ instance->active[nodeIndex] };
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(readback, 0, _ocean->LatestNodeVertexBuffer(node), 0, bufferBytes);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				std::memcpy(bytes.data(), _device->GetMappedAddress(readback), bytes.size());

				const float size{ _ocean->NodeSizeMeters(node.key.lod) };
				const float originX{ static_cast<float>(node.key.gridX) * size };
				const float originZ{ static_cast<float>(node.key.gridZ) * size };
				for (uint32_t patch = 0; patch < patches * patches; ++patch)
				{
					for (uint32_t local = 0; local < 81; ++local)
					{
						const uint32_t x{ patch % patches * 8 + local % 9 };
						const uint32_t z{ patch / patches * 8 + local / 9 };
						if (x != 0 && z != 0 && x != quads && z != quads)
						{
							continue; // 内部頂点は共有されない
						}
						uint32_t words[2]{};
						std::memcpy(words, bytes.data() + 32 + (static_cast<size_t>(patch) * 81 + local) * 16, sizeof(words));
						const int16_t s[3]{ static_cast<int16_t>(words[0] & 0xFFFFu), static_cast<int16_t>(words[0] >> 16),
							static_cast<int16_t>(words[1] & 0xFFFFu) };
						// VS と同じ演算順: bias + float(s)·step(DequantizeMeshVertexPosition)→ + 原点(回転なしの平行移動)。
						const float position[3]{
							(node.quantBias[0] + static_cast<float>(s[0]) * node.quantStep) + originX,
							node.quantBias[1] + static_cast<float>(s[1]) * node.quantStep,
							(node.quantBias[2] + static_cast<float>(s[2]) * node.quantStep) + originZ };
						// 同一点 = 未変位の格子点(LOD0 頂点間隔の整数座標)。
						const int64_t ix{ (static_cast<int64_t>(node.key.gridX) * quads + x) * (int64_t{ 1 } << node.key.lod) };
						const int64_t iz{ (static_cast<int64_t>(node.key.gridZ) * quads + z) * (int64_t{ 1 } << node.key.lod) };
						const uint64_t key{ (static_cast<uint64_t>(ix + (int64_t{ 1 } << 31)) << 32)
							| static_cast<uint32_t>(iz + (int64_t{ 1 } << 31)) };
						const auto [it, inserted]{ seen.try_emplace(key, SharedVertex{ { position[0], position[1], position[2] }, nodeIndex }) };
						if (inserted || it->second.nodeIndex == nodeIndex)
						{
							continue; // 初出、または同一ノード内のパッチ境界の重複
						}
						++compared;
						if (position[0] != it->second.position[0] || position[1] != it->second.position[1]
							|| position[2] != it->second.position[2])
						{
							++mismatched;
							for (int axis = 0; axis < 3; ++axis)
							{
								worstError = (std::max)(worstError, std::fabs(position[axis] - it->second.position[axis]));
							}
						}
					}
				}
			}
			EXPECT_GT(compared, 0u) << label;
			EXPECT_EQ(mismatched, 0u) << label << ": 共有頂点 " << compared << " 組中 " << mismatched
				<< " 組が不一致(最大 " << worstError << "m)";
		} };

		const Vector3f camera{ 10.0f, 5.0f, 10.0f };
		RunFrame(1, camera);
		const uint32_t active{ _ocean->ActiveNodeCount() };
		checkSharedVertices("High frame 1");

		// Low: 遠景は 4 フレームに 1 回の世代。世代外フレームで遠景を飛ばし、遠景接触頂点を凍結する経路を通す。
		_ocean->SetQuality(0);
		uint32_t fewestGenerated{ active };
		for (uint64_t frame = 10; frame < 15; ++frame)
		{
			RunFrame(frame, camera);
			fewestGenerated = (std::min)(fewestGenerated, _ocean->GeneratedNodeCount());
			checkSharedVertices("Low frame " + std::to_string(frame));
		}
		EXPECT_LT(fewestGenerated, active) << "世代外フレーム(遠景を生成しない)が一度も無い = 凍結経路を検証できていない";

		// カメラ移動で cut が変わる(新ノード)= 世代外でも前倒しして一致を保つ。
		const Vector3f moved{ 900.0f, 5.0f, -700.0f };
		for (uint64_t frame = 15; frame < 18; ++frame)
		{
			RunFrame(frame, moved);
			checkSharedVertices("Low moved frame " + std::to_string(frame));
		}

		_ocean->SetQuality(2);
		_device->DestroyBuffer(readback);
		_ocean->Release(handle);
	}

	TEST_F(OceanFeatureTest, MeasureFrameCostByResolutionAndQuality)
	{
		// 計測(回帰しきい値なし): FFT 4 カスケード + 泡 + 全ノード頂点生成の 1 フレーム壁時計(Execute + WaitIdle ≈ GPU 時間)。
		// N=512 は PL_Sponza の設定(1152 → 512 丸め)。数値は stdout(GPU 依存なので assert しない)。
		for (const uint32_t resolution : { 128u, 256u, 512u })
		{
			OceanSettings settings{};
			settings.simulation.spectrum.resolution = resolution;
			const OceanHandle handle{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
			ASSERT_NE(_ocean->GetInstance(handle), nullptr);
			const Vector3f camera{ 10.0f, 5.0f, 10.0f };
			const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
				Vector3f{ -camera.GetX(), -camera.GetY(), -camera.GetZ() }) };
			const Frustum frustum{ Frustum::FromViewProjection<DepthConvention::Reversed>(
				Matrix44f::PerspectiveInfiniteReverseRh(1.0472f, 16.0f / 9.0f, 0.1f) * worldToView) };
			RunFrame(1, camera);
			RunFrame(2, camera);
			RenderGraphProfiler profiler{ *_device };
			const auto measure{ [&](const char* label, const uint64_t firstFrame, const Frustum* f) {
				// GPU 時間 = RenderGraphProfiler(パスごとの GPU タイムスタンプ)。最初の MaxFramesInFlight フレームは
				// 回収前なので捨て、以降の平均を取る。壁時計(Execute+WaitIdle。CPU の compile/upload/同期込み)も併記。
				constexpr uint64_t kWarm{ 4 };
				constexpr uint64_t kFrames{ 12 };
				std::map<std::string, double> perPass{};
				double gpuTotal{ 0.0 };
				uint32_t samples{ 0 };
				const auto t0{ std::chrono::steady_clock::now() };
				for (uint64_t frame = firstFrame; frame < firstFrame + kFrames; ++frame)
				{
					RunFrame(frame, camera, f, &profiler);
					if (frame - firstFrame >= kWarm)
					{
						for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
						{
							perPass[std::string{ AsChar(timing.passName.c_str()) }] += timing.milliseconds;
							gpuTotal += timing.milliseconds;
						}
						++samples;
					}
				}
				const double wallMs{ std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / kFrames };
				const double inv{ samples > 0 ? 1.0 / samples : 0.0 };
				std::printf("[ocean cost] N=%u %-26s GPU %6.3f ms  wall %6.3f ms  (active=%u generated=%u)\n", resolution, label,
					gpuTotal * inv, wallMs, _ocean->ActiveNodeCount(), _ocean->GeneratedNodeCount());
				for (const auto& [name, ms] : perPass)
				{
					if (ms * inv >= 0.05)
					{
						std::printf("[ocean cost]     %-28s %6.3f ms\n", name.c_str(), ms * inv);
					}
				}
			} };
			_ocean->SetQuality(2);
			measure("High, no frustum (all)", 10, nullptr);
			measure("High, 60deg frustum", 20, &frustum);
			_ocean->SetQuality(1);
			measure("Medium, 60deg frustum", 30, &frustum);
			_ocean->SetQuality(0);
			measure("Low, 60deg frustum", 40, &frustum);
			_ocean->SetQuality(2);
			// 設定変更(風速)の CPU 停止時間: 振幅上限 + 傾き分散表の再計算 + H0 dirty。エディタでスライダを動かすたびに走る。
			{
				OceanSettings changed{ settings };
				changed.simulation.spectrum.windSpeed = 9.0f;
				const auto t0{ std::chrono::steady_clock::now() };
				_ocean->SetSettings(handle, changed);
				const double ms{ std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() };
				std::printf("[ocean cost] N=%u SetSettings (CPU stall)     %7.3f ms\n", resolution, ms);
			}
			_ocean->Release(handle);
		}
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
			params.lod0SizeMeters = _ocean->NodeSizeMeters(0); // LOD0 辺長 = patchLength × 64/256(格子整合込み)
			params.lodCount = OceanFeature::kLodCount;
			params.lodDistanceScale = 1.0f; // テストは SetScreenDensity を呼ばない = コンポーネント値そのまま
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

	TEST_F(OceanFeatureTest, DefaultScreenDensityKeepsCutWithinBudget)
	{
		// 遠景 LOD の画面密度(Ocean.md §1 メッシュ): r.Ocean.MeshPixelsPerQuad 既定 16px・1080p/60° で、cut が予算に
		// 頭打ちせず(距離基準どおり LOD0 まで届く)、三角形数が AAA の目安に収まる。4K は参考出力のみ(予算で頭打ち可)。
		OceanSettings settings{};
		settings.simulation.spectrum.resolution = 128;
		const OceanHandle handle{ _ocean->Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(_ocean->GetInstance(handle), nullptr);
		const Vector3f camera{ 10.0f, 5.0f, 10.0f };
		RunFrame(1, camera); // トポロジ確定(LOD0 辺長の格子整合)
		// 参考: 予算なしの cut ノード数と実効スケールの関係(予算・既定密度を決める材料。assert しない)。
		for (const float scale : { 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 2.5f })
		{
			OceanCutParams params{};
			params.lod0SizeMeters = _ocean->NodeSizeMeters(0);
			params.lodCount = OceanFeature::kLodCount;
			params.lodDistanceScale = scale;
			params.maxNodes = 100000;
			params.heightBound = _ocean->Simulation().HeightBound();
			std::vector<OceanNodeKey> cut{};
			ComputeOceanCut(params, camera, cut);
			std::printf("[ocean density] unbudgeted lodScale %.2f: nodes %zu\n", scale, cut.size());
		}
		const float tanHalfFov{ std::tan(0.5f * 1.0472f) };
		for (const uint32_t height : { 1080u, 2160u })
		{
			const float viewPixelScale{ 0.5f * static_cast<float>(height) / tanHalfFov };
			OceanCutParams params{};
			params.lod0SizeMeters = _ocean->NodeSizeMeters(0);
			params.lodCount = OceanFeature::kLodCount;
			params.lodDistanceScale = OceanFeature::ScreenDensityLodScale(viewPixelScale, 16.0f); // r.Ocean.MeshPixelsPerQuad 既定
			params.maxNodes = OceanFeature::kMaxActiveNodes;
			params.heightBound = _ocean->Simulation().HeightBound();
			std::vector<OceanNodeKey> cut{};
			ComputeOceanCut(params, camera, cut);
			const uint64_t triangles{ static_cast<uint64_t>(cut.size()) * OceanFeature::kNodeQuadsPerSide
				* OceanFeature::kNodeQuadsPerSide * 2u };
			std::printf("[ocean density] height %u: lodScale %.2f, nodes %zu / %u, triangles %llu\n", height,
				params.lodDistanceScale, cut.size(), OceanFeature::kMaxActiveNodes, static_cast<unsigned long long>(triangles));
			if (height == 1080u)
			{
				EXPECT_LE(cut.size() + 3u, static_cast<size_t>(OceanFeature::kMaxActiveNodes)) << "既定密度で予算に頭打ちしている";
				EXPECT_LT(triangles, 3000000u) << "旧 256² quad × 126 ノード = 1,650 万三角形";
			}
		}
		_ocean->Release(handle);
	}

	// ---- 性能計測(フルパイプライン = FFT/泡 + 頂点生成 + シーンコピー + 水面ラスタ)。opt-in:
	//      Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=OceanPerformance.*
	//      取り決めは CloudPerformanceTest と同じ: 検証レイヤ無効・ウォームアップを捨てる・**構成は交互に測る**
	//      (同じバイナリでも実行ごとに 2 割ぶれる)。構成ごとに中央値と最小値(競合の少ない回)を出す。合否判定は置かない。 ----
	namespace
	{
		using OceanPerfViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		constexpr uint32_t kOceanPerfWidth{ 1920 };
		constexpr uint32_t kOceanPerfHeight{ 1080 };
		constexpr uint32_t kOceanPerfWarmupFrames{ 24 };
		constexpr uint32_t kOceanPerfMeasureFrames{ 32 }; // 遠景の世代周期(Medium 2 / Low 4)の整数倍
		constexpr uint32_t kOceanPerfRepetitions{ 5 };

		/** 1 フレームぶんの GPU 時間(ms。RenderGraphProfiler のパス名で分類)。 */
		struct OceanPerfFrameCost final
		{
			double simulationMs{ 0.0 }; // FFT / 泡 / mip(Ocean* のうち頂点生成とシーンコピー以外)
			double vertexGenMs{ 0.0 };  // OceanVertexGen
			double sceneCopyMs{ 0.0 };  // OceanSceneCopy
			double waterMs{ 0.0 };      // Water(水面ラスタ + forward シェーディング + 水面 SSR)
			double frameMs{ 0.0 };      // 全パス合計
		};

		[[nodiscard]] OceanPerfFrameCost CollectOceanPerfCost(const RenderGraphProfiler& profiler,
			std::map<std::string, double>* perPass = nullptr)
		{
			OceanPerfFrameCost cost{};
			for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
			{
				const std::string name{ AsChar(timing.passName.c_str()) };
				if (perPass != nullptr)
				{
					(*perPass)[name] += timing.milliseconds;
				}
				cost.frameMs += timing.milliseconds;
				if (name == "OceanVertexGen") { cost.vertexGenMs += timing.milliseconds; }
				else if (name == "OceanSceneCopy") { cost.sceneCopyMs += timing.milliseconds; }
				else if (name == "Water") { cost.waterMs += timing.milliseconds; }
				else if (name.rfind("Ocean", 0) == 0) { cost.simulationMs += timing.milliseconds; }
			}
			return cost;
		}

		[[nodiscard]] double OceanPerfPercentile(std::vector<double> values, const double fraction)
		{
			if (values.empty()) { return 0.0; }
			std::sort(values.begin(), values.end());
			const size_t index{ static_cast<size_t>(fraction * static_cast<double>(values.size() - 1) + 0.5) };
			return values[(std::min)(index, values.size() - 1)];
		}
	}

	TEST(OceanPerformance, DISABLED_SteadyStateWaterCost)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"OceanPerfTest" } };
		RenderGraphProfiler profiler{ system.GetDevice() };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.VisBuffer 1");
		(void)console.Execute(u8"r.AA 0");             // velocity は水面があれば作られる(VelocityNode)
		(void)console.Execute(u8"r.AutoExposure 0");
		(void)console.Execute(u8"r.SSR 0");            // Hi-Z を水面 SSR のぶんだけにする
		(void)console.Execute(u8"r.VolumetricFog 0");
		(void)console.Execute(u8"r.VolumetricClouds 0");
		scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

		GpuDirectionalLight sun{};
		sun.intensity = 4.0f;
		const Vector3f sunDirection{ Vector3f{ 0.3f, -0.5f, 0.8f }.NormalizedUnsafe() };
		sun.direction[0] = sunDirection.GetX();
		sun.direction[1] = sunDirection.GetY();
		sun.direction[2] = sunDirection.GetZ();
		sun.angularRadius = 0.00465f;
		(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

		OceanSettings settings{};
		settings.simulation.spectrum.resolution = 256;
		OceanFeature& ocean{ scene.GetOceanFeature() };
		const OceanHandle oceanHandle{ ocean.Acquire(settings, Matrix44f::Identity, 1) };
		ASSERT_NE(ocean.GetInstance(oceanHandle), nullptr);

		// 海面 10m から水平に見る(画面下半分が水面、水平線まで LOD が並ぶ)。波は時間で動かす(頂点生成の実負荷)。
		const Vector3f cameraWs{ 10.0f, 10.0f, 10.0f };
		// 構成ごとに変える描画条件(解像度 = 画素数への比例 / 俯仰 = 水面の画面被覆)。
		uint32_t perfWidth{ kOceanPerfWidth };
		uint32_t perfHeight{ kOceanPerfHeight };
		float perfPitchRadians{ 0.0f };
		uint64_t frameIndex{ 0 };
		rhi::SyncPoint lastSync{};
		std::map<std::string, double>* perPassSink{ nullptr }; // 非 null の間、パス別時間を積む(最終反復の内訳表示)
		const auto runFrame{ [&]() {
			const uint64_t frame{ frameIndex++ };
			system.GetDevice().BeginFrame();
			profiler.BeginFrame();
			system.GetUploads().RetireCompleted();
			system.GetUploads().Flush();

			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromRotationY(3.14159265f) * Quaternion::FromRotationX(perfPitchRadians), cameraWs) };
			RenderView view{};
			view.SetDimensions(perfWidth, perfHeight);
			view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(perfWidth) / static_cast<float>(perfHeight), 0.1f));
			view.SetViewId(1);
			view.SetNearPlane(0.1f);
			view.SetTimeSeconds(static_cast<double>(frame) / 60.0);
			RenderViewSettings viewSettings{};
			viewSettings.showGrid = false;
			view.SetSettings(viewSettings);
			view.SetFrameIndex(frame);

			OceanPerfViewConstants perView{};
			perView.viewProj = view.ViewProj();
			perView.invViewProj = view.ViewProj().InverseFast();
			perView.cameraWorldPos = cameraWs;
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			perView.frameIndex = static_cast<uint32_t>(frame);
			const rhi::TransientAllocation viewConstants{
				system.GetDevice().AllocateTransient(sizeof(OceanPerfViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(OceanPerfViewConstants));
			view.SetViewConstants(viewConstants.gpuAddress);

			RenderGraph graph{ system.GetDevice(), pool, &profiler, &taskSystem };
			const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view,
				system.GetOrCreateViewState(1)) };
			// 最終色の読み手(副作用パス)。ハーネスには出力先が無いので、これが無いと最終色へ書くパス = Water・
			// 後処理が「読まれない出力」として cull され、計測から消える(FullPipelineStabilityTest の readback と同じ理由)。
			// 読み戻しはしない = 計測値に余計な転送を足さない。
			struct OceanPerfSinkData final
			{
				RGTextureSRV color{};
			};
			(void)graph.AddComputePass<OceanPerfSinkData>(u8"OceanPerfOutputSink",
				[&](ComputePassBuilder& builder, OceanPerfSinkData& data)
				{
					data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::SrvCompute);
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const OceanPerfSinkData&, rhi::CommandContext&) {});
			graph.Compile();
			lastSync = graph.Execute();
			system.GetDevice().EndFrame();
			return CollectOceanPerfCost(profiler, perPassSink);
		} };

		// 構成 = 既定へ戻すコマンド列 + 構成ごとの上書き(最大 3)。水面 1 パスの内訳は「基準 − 要素を止めた構成」で読む。
		// ローカルライトはこのシーンに無いので差が出ない(クラスタ index の計算だけ)= 構成に含めない。
		struct OceanPerfScenario final
		{
			const char* label;
			const char8_t* commands[3];
			uint32_t width{ kOceanPerfWidth };
			uint32_t height{ kOceanPerfHeight };
			float pitchRadians{ 0.0f }; // X 軸回り(符号は構図で確認: 空だけ = 水面の画素がほぼ無い)
		};
		const char8_t* const resetCommands[]{ u8"r.Ocean.Quality 1", u8"r.Ocean.MeshPixelsPerQuad 16", u8"r.Ocean.Reflection 1",
			u8"r.Ocean.HiZ 1", u8"r.Ocean.Skirt 1", u8"r.Ocean.ProfileDisable 0" };
		// 画素比例か固定費かを分ける: 解像度 1/4・水面の画面被覆 0(上向き)/ 全面(下向き)。
		// 画面全面が水面(俯角 1.0rad)で要素を 1 つずつ止め、基準との差で内訳を読む。水平線構図(基準)も併記。
		// 注意: このシーンは海 + 空 + 太陽だけ = SSR は即座に空へ抜け、屈折の背景も空、影の caster も無い。
		// 実シーン(岸・船・構造物)では SSR/屈折/影の取り分が増える。
		constexpr float kDown{ -1.0f };
		const OceanPerfScenario scenarios[]{
			{ "horizon 1080p", { nullptr, nullptr, nullptr } },
			{ "down baseline", { nullptr, nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down SSR off", { u8"r.Ocean.Reflection 0", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down SSR linear", { u8"r.Ocean.HiZ 0", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down refraction off", { u8"r.Ocean.ProfileDisable 1", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down sun shadow off", { u8"r.Ocean.ProfileDisable 2", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down IBL/probes off", { u8"r.Ocean.ProfileDisable 4", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down atmosphere off", { u8"r.Ocean.ProfileDisable 16", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down skirt off", { u8"r.Ocean.Skirt 0", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down cascade0 only", { u8"r.Ocean.ProfileDisable 1024", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down foam off", { u8"r.Ocean.ProfileDisable 512", nullptr, nullptr }, kOceanPerfWidth, kOceanPerfHeight, kDown },
			{ "down everything off", { u8"r.Ocean.Reflection 0", u8"r.Ocean.ProfileDisable 4095", u8"r.Ocean.Skirt 0" },
				kOceanPerfWidth, kOceanPerfHeight, kDown },
		};
		struct OceanPerfSamples final
		{
			std::vector<double> simulation, vertexGen, sceneCopy, water, frame;
			uint32_t activeNodes{ 0 };
			double generatedNodes{ 0.0 };
			std::map<std::string, double> lastPerPass{}; // 最終反復のパス別合計(÷ 計測フレーム数で平均)
		};
		std::vector<OceanPerfSamples> samples(std::size(scenarios));
		for (uint32_t repetition = 0; repetition < kOceanPerfRepetitions; ++repetition)
		{
			for (size_t i = 0; i < std::size(scenarios); ++i)
			{
				perfWidth = scenarios[i].width;
				perfHeight = scenarios[i].height;
				perfPitchRadians = scenarios[i].pitchRadians;
				for (const char8_t* command : resetCommands)
				{
					(void)console.Execute(command);
				}
				for (const char8_t* command : scenarios[i].commands)
				{
					if (command != nullptr)
					{
						(void)console.Execute(command);
					}
				}
				for (uint32_t frame = 0; frame < kOceanPerfWarmupFrames; ++frame) { (void)runFrame(); }
				OceanPerfFrameCost sum{};
				double generated{ 0.0 };
				const bool lastRepetition{ repetition + 1 == kOceanPerfRepetitions };
				if (lastRepetition)
				{
					samples[i].lastPerPass.clear();
					perPassSink = &samples[i].lastPerPass;
				}
				for (uint32_t frame = 0; frame < kOceanPerfMeasureFrames; ++frame)
				{
					const OceanPerfFrameCost cost{ runFrame() };
					sum.simulationMs += cost.simulationMs;
					sum.vertexGenMs += cost.vertexGenMs;
					sum.sceneCopyMs += cost.sceneCopyMs;
					sum.waterMs += cost.waterMs;
					sum.frameMs += cost.frameMs;
					generated += ocean.GeneratedNodeCount();
				}
				perPassSink = nullptr;
				system.GetDevice().WaitCpu(lastSync);
				system.GetDevice().WaitIdle();
				const double inv{ 1.0 / kOceanPerfMeasureFrames };
				samples[i].simulation.push_back(sum.simulationMs * inv);
				samples[i].vertexGen.push_back(sum.vertexGenMs * inv);
				samples[i].sceneCopy.push_back(sum.sceneCopyMs * inv);
				samples[i].water.push_back(sum.waterMs * inv);
				samples[i].frame.push_back(sum.frameMs * inv);
				samples[i].activeNodes = ocean.ActiveNodeCount();
				samples[i].generatedNodes = generated * inv;
			}
		}

		const uint64_t trianglesPerNode{ static_cast<uint64_t>(OceanFeature::kNodeQuadsPerSide) * OceanFeature::kNodeQuadsPerSide * 2u };
		std::printf("[ocean perf] node grid %u quads/side, %u LODs, repetitions %u (median / min ms)\n",
			OceanFeature::kNodeQuadsPerSide, OceanFeature::kLodCount, kOceanPerfRepetitions);
		for (size_t i = 0; i < std::size(scenarios); ++i)
		{
			const OceanPerfSamples& s{ samples[i] };
			std::printf("[ocean perf] %-24s nodes %3u (gen %5.1f) tris %8llu | sim %6.3f/%6.3f  vgen %6.3f/%6.3f  copy %6.3f/%6.3f  water %6.3f/%6.3f  frame %6.3f/%6.3f\n",
				scenarios[i].label, s.activeNodes, s.generatedNodes, static_cast<unsigned long long>(s.activeNodes * trianglesPerNode),
				OceanPerfPercentile(s.simulation, 0.5), OceanPerfPercentile(s.simulation, 0.0),
				OceanPerfPercentile(s.vertexGen, 0.5), OceanPerfPercentile(s.vertexGen, 0.0),
				OceanPerfPercentile(s.sceneCopy, 0.5), OceanPerfPercentile(s.sceneCopy, 0.0),
				OceanPerfPercentile(s.water, 0.5), OceanPerfPercentile(s.water, 0.0),
				OceanPerfPercentile(s.frame, 0.5), OceanPerfPercentile(s.frame, 0.0));
			for (const auto& [name, totalMs] : s.lastPerPass)
			{
				const double averageMs{ totalMs / kOceanPerfMeasureFrames };
				if (averageMs >= 0.05)
				{
					std::printf("[ocean perf]     %-32s %6.3f ms\n", name.c_str(), averageMs);
				}
			}
		}

		std::fflush(stdout); // 後始末で落ちても表は残す

		(void)console.Execute(u8"r.Ocean.Quality 1");
		(void)console.Execute(u8"r.Ocean.MeshPixelsPerQuad 16");
		ocean.Release(oceanHandle);
		// Release が積んだ転送を送り切ってから破棄する(GpuUploadManager は未送信のまま破棄すると Expects で止まる)。
		system.GetUploads().Flush();
		system.GetDevice().WaitIdle();
		system.GetUploads().RetireCompleted();
	}

	// 不透明 VisBuffer 経路(r.Ocean.Forward 0)のリゾルブ(OceanResolve.slang)がスロットブロックの magic を確かめること。
	//   正例: 正しいブロック = 水面が描かれマゼンタ 0(形(WaterSlotParams)が C++ の WaterSlotParamsGpu とずれる・判定を取り違えると落ちる)。
	//   負例: magic を壊したブロック = 診断マゼンタ(判定を消すと、壊れたブロックのまま bindless 参照へ進んで普通の水面になり落ちる)。
	TEST(OceanResolvePipeline, OpaqueVisBufferOceanChecksSlotMagic)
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

			ScopedCVars cvars{}; // 抜けるときに元へ戻す(後続テストの描画経路を変えない)
			ASSERT_TRUE(cvars.Set(u8"r.Ocean.Forward", u8"0"));
			(void)cvars.Set(u8"r.VisBuffer", u8"1");
			(void)cvars.Set(u8"r.AA", u8"0");
			(void)cvars.Set(u8"r.AutoExposure", u8"0");
			(void)cvars.Set(u8"r.VolumetricClouds", u8"0");
			(void)cvars.Set(u8"r.VolumetricFog", u8"0");
			(void)cvars.Set(u8"r.SSR", u8"0");
			(void)cvars.Set(u8"r.Bloom", u8"0");
			scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			const Vector3f sunDirection{ Vector3f{ 0.3f, -0.5f, 0.8f }.NormalizedUnsafe() };
			sun.direction[0] = sunDirection.GetX();
			sun.direction[1] = sunDirection.GetY();
			sun.direction[2] = sunDirection.GetZ();
			sun.angularRadius = 0.00465f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

			OceanSettings settings{};
			settings.simulation.spectrum.resolution = 128;
			OceanFeature& ocean{ scene.GetOceanFeature() };
			const OceanHandle oceanHandle{ ocean.Acquire(settings, Matrix44f::Identity, 1) };
			ASSERT_NE(ocean.GetInstance(oceanHandle), nullptr);

			constexpr uint32_t kWidth{ 64 };
			constexpr uint32_t kHeight{ 64 };
			constexpr uint32_t kRowPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
			constexpr uint32_t kBytes{ kRowPitch * kHeight };
			// 海面 10m から 1rad 見下ろす = 画面の全面が水面。
			const Vector3f cameraWs{ 10.0f, 10.0f, 10.0f };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromRotationX(-1.0f), cameraWs) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };

			// 露出は view のポストプロセス(このハーネスには解決役が無い)。無いと露出が掛からず白飛びし、トーンマップが色相を
			// 白へ寄せてマゼンタと水の色が見分けられない。手動露出(既定の EV100)で日中の明るさにする。
			PostProcessSnapshot postProcess{};
			postProcess.Reset();
			ASSERT_TRUE(postProcess.Edit<ExposureParams>([](ExposureParams& exposure) { exposure.mode = ExposureMode::Manual; }));

			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({ .sizeInBytes = kBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"OceanResolveReadback" }) };
			struct ImageStats final
			{
				uint32_t magentaPixels{ 0 };
				double meanR{ 0.0 };
				double meanG{ 0.0 };
				double meanB{ 0.0 };
			};
			uint64_t frameCounter{ 0 };
			const auto render = [&](const char* label)
			{
				constexpr uint32_t kFrames{ 4 }; // FFT・cut・頂点生成が 1 巡して水面が出るまで
				for (uint32_t i = 0; i < kFrames; ++i)
				{
					const uint64_t frame{ frameCounter++ };
					system.GetDevice().BeginFrame();
					system.GetUploads().RetireCompleted();
					system.GetUploads().Flush();
					RenderView view{};
					view.SetDimensions(kWidth, kHeight);
					view.SetViewTransforms(worldToView, viewToClip);
					view.SetViewId(1);
					view.SetNearPlane(0.1f);
					view.SetTimeSeconds(static_cast<double>(frame) / 60.0);
					RenderViewSettings viewSettings{};
					viewSettings.showGrid = false;
					view.SetSettings(viewSettings);
					view.SetFrameIndex(frame);
					view.SetPostProcess(&postProcess);
					OceanPerfViewConstants perView{};
					perView.viewProj = view.ViewProj();
					perView.invViewProj = view.ViewProj().InverseFast();
					perView.cameraWorldPos = cameraWs;
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = static_cast<uint32_t>(frame);
					const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(OceanPerfViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(OceanPerfViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ system.GetDevice(), pool };
					const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(
						graph, &scene, view, system.GetOrCreateViewState(1)) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OceanResolveReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData { RGTextureSRV color{}; };
					graph.AddComputePass<CopyData>(u8"OceanResolveCopy",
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

				// BGRA8。マゼンタ = R と B が高く G が低い(診断色 (0.5, 0, 0.5) を照らした結果。海の色は青緑で R が低い)。
				const auto* mapped{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
				uint32_t magentaPixels{ 0 };
				double sumB{ 0.0 };
				double sumG{ 0.0 };
				double sumR{ 0.0 };
				for (uint32_t y = 0; y < kHeight; ++y)
				{
					for (uint32_t x = 0; x < kWidth; ++x)
					{
						const uint8_t* p{ mapped + y * kRowPitch + x * 4 };
						const int32_t b{ p[0] };
						const int32_t g{ p[1] };
						const int32_t r{ p[2] };
						sumB += b;
						sumG += g;
						sumR += r;
						if (r > 24 && b > 24 && g * 2 < (std::min)(r, b))
						{
							++magentaPixels;
						}
					}
				}
				const double pixelCount{ static_cast<double>(kWidth) * kHeight };
				ImageStats stats{};
				stats.magentaPixels = magentaPixels;
				stats.meanR = sumR / pixelCount;
				stats.meanG = sumG / pixelCount;
				stats.meanB = sumB / pixelCount;
				std::printf("[ocean resolve] %s: 平均 RGB = (%.1f, %.1f, %.1f) / マゼンタ画素 %u / %u\n",
					label, stats.meanR, stats.meanG, stats.meanB, magentaPixels, kWidth * kHeight);
				return stats;
			};

			// 正例: 正しいスロットブロック。
			const ImageStats valid{ render("正しい magic") };
			EXPECT_GT(valid.meanB + valid.meanG, 10.0) << "前提: 水面が描かれている(真っ黒ではない)";
			EXPECT_EQ(valid.magentaPixels, 0u) << "不透明経路の海が診断マゼンタ(スロットブロックの magic 不一致)";

			// 負例: 海のスロットブロック(登録済みの CPU 正本から magic = 'OCEA' の 32B を探す)の magic だけを壊す。
			// slot / paramsSrv は正しいまま = 判定が無ければ普通に水面が描けてしまう(判定の有無だけを見分ける)。
			constexpr uint32_t kOceanSlotMagic{ 0x4145434Fu }; // 'OCEA'(WaterShading.slang の kOceanSlotMagic)
			constexpr uint32_t kSlotBlockBytes{ 32 };
			MaterialSystem& materials{ system.GetMaterialSystem() };
			uint32_t corruptedBlocks{ 0 };
			for (uint32_t offset = 0; ; offset += 4)
			{
				const Span<const std::byte> block{ materials.ReadBlock(offset, kSlotBlockBytes) };
				if (block.empty())
				{
					break;
				}
				uint32_t words[kSlotBlockBytes / 4]{};
				std::memcpy(words, block.data(), sizeof(words));
				if (words[2] != kOceanSlotMagic)
				{
					continue;
				}
				words[2] = 0u;
				ASSERT_TRUE(materials.UpdateBlock(offset, Span<const std::byte>{ reinterpret_cast<const std::byte*>(words), sizeof(words) }));
				++corruptedBlocks;
				offset += kSlotBlockBytes - 4;
			}
			ASSERT_GT(corruptedBlocks, 0u) << "前提: 海のスロットブロックが MaterialSystem に登録されている";
			const ImageStats corrupted{ render("壊した magic") };
			EXPECT_GT(corrupted.magentaPixels, kWidth * kHeight * 9 / 10)
				<< "magic を壊したスロットブロックで水面が描かれた(リゾルブが magic を確かめていない)";

			system.GetDevice().DestroyBuffer(readback);
			ocean.Release(oceanHandle);
			system.GetUploads().Flush();
			system.GetDevice().WaitIdle();
			system.GetUploads().RetireCompleted();
		}
	}
}
