// 太陽の影のキャッシュ(Docs/Design/ShadowCache.md §7.2)の GPU 試験: キャッシュあり(r.Shadow.Cache 2)と毎フレーム全部描き直し
// (ForceRebuild)の影マップを同じシーン・同じフレームで比べる。窓が動かない場面はビット一致(M)、窓が動く場面は辺の上の画素だけが
// 違ってよい(S)。各試験は故障を注入した 3 つ目の描き手が「違う」ことも確かめる(検査が働くことの保証)。
#include "Shadow/CascadedShadowRenderer.h"
#include "Shadow/MeshletShadowPass.h"
#include "Shadow/ShadowCache.h"
#include "VisBuffer/MeshletCullPass.h"
#include "VisBuffer/MeshletScene.h"
#include <ZnRenderer/MaterialCollectionBuffer.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnCore/Math/Vector4.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h> // ページ化メッシュの書き出し / 読み込み
#include <ZnCore/Console/Console.h>
#include <ZenTesting/TempDirectory.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace zen
{
	namespace
	{
		constexpr uint32_t kResolution{ 64 };      // 試験は小さな影マップ(タイル = 4 テクセル)
		constexpr uint32_t kRowPitch{ 256 };       // 64 × 4 B(D32)= 行ピッチの整列単位ちょうど
		constexpr uint32_t kMapBytes{ kResolution * kRowPitch };
		constexpr float kShadowDistance{ 8.0f };
		const Vector3f kSun{ 0.3f, -0.8f, 0.2f };

		// 中心 0・半分の大きさ 0.5 の箱(面ごとに 4 頂点。外向きの巻き順)。
		RenderMeshData MakeBoxMesh()
		{
			RenderMeshData mesh{};
			const float faces[6][3][3]{
				{ { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } }, { { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
				{ { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } }, { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
				{ { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } } };
			for (const auto& face : faces)
			{
				const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
				const float corners[4][2]{ { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
				for (const auto& corner : corners)
				{
					StaticMeshVertex v{};
					for (int32_t axis = 0; axis < 3; ++axis)
					{
						v.position[axis] = 0.5f * (face[0][axis] + corner[0] * face[1][axis] + corner[1] * face[2][axis]);
						v.normal[axis] = face[0][axis];
						v.tangent[axis] = face[1][axis];
					}
					v.tangent[3] = 1.0f;
					mesh.vertices.push_back(v);
				}
				mesh.indices.insert(mesh.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, static_cast<uint32_t>(mesh.indices.size()), 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, -0.5f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
			return mesh;
		}

		// 起伏のある格子(cells × cells・1 m 間隔。法線 +Y)。ページ化して常駐の変化で影の形が変わる試験に使う。
		RenderMeshData MakeBumpyGrid(const uint32_t cells)
		{
			RenderMeshData mesh{};
			for (uint32_t z = 0; z <= cells; ++z)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = static_cast<float>(x) - 0.5f * static_cast<float>(cells);
					v.position[1] = 2.0f + 1.5f * std::sin(static_cast<float>(x) * 0.7f) * std::cos(static_cast<float>(z) * 0.6f);
					v.position[2] = static_cast<float>(z) - 0.5f * static_cast<float>(cells);
					v.normal[1] = 1.0f;
					v.tangent[0] = 1.0f;
					v.tangent[3] = 1.0f;
					mesh.vertices.push_back(v);
				}
			}
			for (uint32_t z = 0; z < cells; ++z)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ z * (cells + 1) + x }, i10{ i00 + 1 }, i01{ i00 + cells + 1 }, i11{ i01 + 1 };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, static_cast<uint32_t>(mesh.indices.size()), 0 });
			const float half{ 0.5f * static_cast<float>(cells) };
			mesh.boundsMin = Vector3f{ -half, 0.5f, -half };
			mesh.boundsMax = Vector3f{ half, 3.5f, half };
			return mesh;
		}

		/** メモリ上のページ本体をすぐ返す読み出し元。 */
		class MemoryPageSource final : public IMeshPageSource
		{
		public:
			explicit MemoryPageSource(std::vector<std::byte> pages) : _pages{ std::move(pages) } {}
			void Request(const uint32_t page, const uint64_t offsetBytes, const uint32_t sizeBytes) override
			{
				_pending[page] = std::vector<std::byte>(_pages.begin() + static_cast<std::ptrdiff_t>(offsetBytes),
					_pages.begin() + static_cast<std::ptrdiff_t>(offsetBytes + sizeBytes));
			}
			Poll TryTake(const uint32_t page, std::vector<std::byte>& out) override
			{
				const auto it{ _pending.find(page) };
				if (it == _pending.end())
				{
					return Poll::Failed;
				}
				out = std::move(it->second);
				_pending.erase(it);
				return Poll::Ready;
			}
			void Cancel(const uint32_t page) override { _pending.erase(page); }

		private:
			std::vector<std::byte> _pages{};
			std::map<uint32_t, std::vector<std::byte>> _pending{};
		};

		[[nodiscard]] Matrix44f Transform(const Vector3f& position, const Vector3f& scale)
		{
			return Matrix44f::FromColumns(Vector4f{ scale.GetX(), 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, scale.GetY(), 0.0f, 0.0f },
				Vector4f{ 0.0f, 0.0f, scale.GetZ(), 0.0f }, Vector4f{ position.GetX(), position.GetY(), position.GetZ(), 1.0f });
		}

		using ShadowMaps = std::array<std::vector<float>, ShadowOutput::kCascadeCount>;

		/** 段ごとに a と b のビットが違うテクセル数。 */
		[[nodiscard]] std::array<uint32_t, ShadowOutput::kCascadeCount> CountDifferences(const ShadowMaps& a, const ShadowMaps& b)
		{
			std::array<uint32_t, ShadowOutput::kCascadeCount> counts{};
			for (uint32_t level = 0; level < ShadowOutput::kCascadeCount; ++level)
			{
				for (size_t i = 0; i < a[level].size(); ++i)
				{
					counts[level] += std::memcmp(&a[level][i], &b[level][i], sizeof(float)) != 0 ? 1u : 0u;
				}
			}
			return counts;
		}

		/**
		* 窓が動いた場面の違いの分類(§7.2 (S)): 深度の差が小さい(maxDepthDelta 以下 = 丸め)テクセルと、被覆が変わった(深度が大きく違う)
		* テクセル。被覆の変化は三角形の辺の上だけ = 少数のはず。
		*/
		struct ScrollDifference final
		{
			uint32_t rounding{ 0 };
			uint32_t coverage{ 0 };
			float maxRoundingDelta{ 0.0f };
		};
		[[nodiscard]] ScrollDifference ClassifyDifferences(const std::vector<float>& a, const std::vector<float>& b, const float maxDepthDelta)
		{
			ScrollDifference result{};
			for (size_t i = 0; i < a.size(); ++i)
			{
				if (std::memcmp(&a[i], &b[i], sizeof(float)) == 0)
				{
					continue;
				}
				const float delta{ std::fabs(a[i] - b[i]) };
				if (delta <= maxDepthDelta)
				{
					++result.rounding;
					result.maxRoundingDelta = (std::max)(result.maxRoundingDelta, delta);
				}
				else
				{
					++result.coverage;
				}
			}
			return result;
		}

		[[nodiscard]] uint32_t Sum(const std::array<uint32_t, ShadowOutput::kCascadeCount>& counts)
		{
			uint32_t total{ 0 };
			for (const uint32_t c : counts)
			{
				total += c;
			}
			return total;
		}

		class ShadowCacheTest : public ::testing::Test
		{
		protected:
			struct Shadower final
			{
				std::unique_ptr<CascadedShadowRenderer> renderer{};
				ShadowClipmapPassInputs inputs{};
			};

			// 既定はデバッグレイヤだけ。GPU-based validation の代表は ShadowCacheGbvTest(展開・書き戻し・層ビットの bindless を GBV で通す)。
			[[nodiscard]] virtual rhi::ValidationLevel GetValidationLevel() const { return rhi::ValidationLevel::DebugLayer; }

			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = GetValidationLevel(),
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_psoCache = std::make_unique<PsoCache>(*_device);
				_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);

				RenderMeshData box{ MakeBoxMesh() };
				BuildMeshlets(box);
				_box = StaticMeshRenderResource::Create(*_device, *_uploads, box, u8"ShadowCacheBox");
				_uploads->Flush();
				_meshes = std::make_unique<MeshFeature>(*_device);
				_scene = std::make_unique<MeshletScene>(*_device);
				_cull = std::make_unique<MeshletCullPass>(*_device, *_shaders, *_psoCache);
				_shadowPass = std::make_unique<MeshletShadowPass>(*_device, *_shaders, *_psoCache);
				_readback = _device->CreateBuffer({ .sizeInBytes = static_cast<uint64_t>(kMapBytes) * ShadowOutput::kCascadeCount * kMaxShadowers,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ShadowCacheReadback" });
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const MeshHandle handle : _handles)
				{
					_meshes->ReleaseMesh(handle);
				}
				_shadowers.clear();
				_shadowPass.reset();
				_cull.reset();
				_scene.reset();
				_meshes.reset();
				_paged.Destroy(*_device);
				_streamer.reset();
				_device->DestroyBuffer(_readback);
				_box.Destroy(*_device);
				_materialShaders.reset();
				_psoCache.reset();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] MeshMaterialBinding MakeDefaultBinding()
			{
				MeshMaterialBinding binding{};
				binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.paramOffset = 0;
				binding.rtDefaultMaterialLayout = true;
				return binding;
			}

			MeshHandle AddBox(const Vector3f& position, const Vector3f& scale)
			{
				const MeshHandle handle{ _meshes->AcquireMesh(_box, { MakeDefaultBinding() }, Transform(position, scale)) };
				_handles.push_back(handle);
				return handle;
			}

			/** 地面(薄い大きな箱)+ 箱 3 つ。 */
			void BuildDefaultScene()
			{
				AddBox(Vector3f{ 0.0f, -0.05f, 0.0f }, Vector3f{ 16.0f, 0.1f, 16.0f });
				AddBox(Vector3f{ 0.3f, 0.5f, 0.5f }, Vector3f{ 0.6f, 1.0f, 0.6f });
				AddBox(Vector3f{ -1.2f, 0.8f, -0.7f }, Vector3f{ 0.4f, 1.6f, 0.4f });
				AddBox(Vector3f{ 2.5f, 1.5f, -3.0f }, Vector3f{ 1.5f, 3.0f, 1.0f });
			}

			Shadower& AddShadower(const ShadowClipmapPassInputs& inputs)
			{
				Shadower shadower{};
				shadower.renderer = std::make_unique<CascadedShadowRenderer>(*_device, *_shaders, *_psoCache);
				shadower.renderer->Settings().resolution = kResolution;
				shadower.renderer->Settings().distance = kShadowDistance;
				shadower.inputs = inputs;
				_shadowers.push_back(std::move(shadower));
				return _shadowers.back();
			}

			/** 1 フレーム: 全部の描き手で影を作り、段ごとの深度を読み戻す。 */
			[[nodiscard]] std::vector<ShadowMaps> RunFrame(const Vector3f& camera, const Vector3f& sun)
			{
				_device->BeginFrame();
				if (_streamer != nullptr)
				{
					_streamer->BeginFrame();
				}
				_scene->Update(*_meshes);

				RenderView view{};
				view.SetDimensions(kResolution, kResolution);
				view.SetViewTransforms(Matrix44f::FromColumns(Vector4f{ 1.0f, 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, 1.0f, 0.0f, 0.0f },
					Vector4f{ 0.0f, 0.0f, 1.0f, 0.0f }, Vector4f{ -camera.GetX(), -camera.GetY(), -camera.GetZ(), 1.0f }),
					Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f));
				view.SetNearPlane(0.1f);
				view.SetFrameIndex(_frame);

				MeshletShadowContext context{};
				context.cullPass = _cull.get();
				context.shadowPass = _shadowPass.get();
				context.scene = _scene.get();
				context.lodPixelThreshold = 1.0f;
				context.unorderedSlots = true;
				context.hierarchyCull = 1;

				RenderGraph graph{ *_device, *_pool };
				if (_streamer != nullptr)
				{
					_streamer->AddUploadPasses(graph); // ページの導入・追い出し(常駐表のコピー)はカリングより前
				}
				_scene->FlushUploads(graph);
				std::vector<ShadowOutput> outputs{};
				for (Shadower& shadower : _shadowers)
				{
					outputs.push_back(shadower.renderer->AddClipmapPasses(graph, view, sun, Span<const DrawPacket>{}, &context, shadower.inputs));
					EXPECT_TRUE(outputs.back().clipmap);
					EXPECT_EQ(outputs.back().count, ShadowOutput::kCascadeCount);
				}
				const uint64_t readbackBytes{ static_cast<uint64_t>(kMapBytes) * ShadowOutput::kCascadeCount * kMaxShadowers };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ShadowCacheReadback", _readback,
					rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData
				{
					RGTextureSRV maps[ShadowOutput::kCascadeCount * kMaxShadowers]{};
				};
				std::array<RGTextureHandle, ShadowOutput::kCascadeCount * kMaxShadowers> maps{};
				const uint32_t mapCount{ static_cast<uint32_t>(outputs.size()) * ShadowOutput::kCascadeCount };
				for (uint32_t i = 0; i < mapCount; ++i)
				{
					maps[i] = outputs[i / ShadowOutput::kCascadeCount].maps[i % ShadowOutput::kCascadeCount];
				}
				graph.AddComputePass<CopyData>(u8"ShadowCacheCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						for (uint32_t i = 0; i < mapCount; ++i)
						{
							data.maps[i] = builder.Read(graph.CreateSRV(maps[i]), rhi::PipelineAccess::CopySrc);
						}
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback = _readback, maps, mapCount](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						for (uint32_t i = 0; i < mapCount; ++i)
						{
							ctx.CopyTextureToBuffer(readback, static_cast<uint64_t>(i) * kMapBytes, registry.GetTexture(maps[i]), 0, 0);
						}
					});
				graph.Compile();
				const rhi::SyncPoint sync{ graph.Execute() };
				_device->EndFrame();
				_device->WaitCpu(sync);
				_meshes->EndFrame();
				++_frame;

				std::vector<ShadowMaps> result(outputs.size());
				const uint8_t* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(_readback)) };
				for (uint32_t i = 0; i < mapCount; ++i)
				{
					std::vector<float>& map{ result[i / ShadowOutput::kCascadeCount][i % ShadowOutput::kCascadeCount] };
					map.resize(static_cast<size_t>(kResolution) * kResolution);
					for (uint32_t y = 0; y < kResolution; ++y)
					{
						std::memcpy(map.data() + static_cast<size_t>(y) * kResolution, bytes + static_cast<uint64_t>(i) * kMapBytes + y * kRowPitch,
							kResolution * sizeof(float));
					}
				}
				return result;
			}

			static constexpr uint32_t kMaxShadowers{ 3 };

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			StaticMeshRenderResource _box{};
			std::unique_ptr<MeshFeature> _meshes{};
			std::unique_ptr<MeshletScene> _scene{};
			std::unique_ptr<MeshletCullPass> _cull{};
			std::unique_ptr<MeshletShadowPass> _shadowPass{};
			std::vector<Shadower> _shadowers{};
			std::vector<MeshHandle> _handles{};
			rhi::BufferHandle _readback{};
			uint64_t _frame{ 1 };
			std::unique_ptr<MeshStreamer> _streamer{}; // ページ化メッシュの試験だけ
			StaticMeshRenderResource _paged{};
		};

		class ShadowCacheGbvTest : public ShadowCacheTest
		{
		protected:
			[[nodiscard]] rhi::ValidationLevel GetValidationLevel() const override { return rhi::ValidationLevel::Full; }
		};

		ShadowClipmapPassInputs CachedInputs()
		{
			ShadowClipmapPassInputs inputs{};
			inputs.mode = 2;
			inputs.settleFrames = 2;
			return inputs;
		}

		ShadowClipmapPassInputs RebuildInputs()
		{
			ShadowClipmapPassInputs inputs{ CachedInputs() };
			inputs.forceRebuild = true;
			return inputs;
		}
	}

	// 静的なシーン: キャッシュあり = 全部描き直しとビット一致(M)。2 フレーム目以降は汚れたタイルが無い = 静的を描かなくても同じ
	// (= キャッシュから展開している)。負例: 最初から静的を描かない描き手は違う。
	TEST_F(ShadowCacheTest, StaticSceneMatchesRebuildAndComesFromCache)
	{
		BuildDefaultScene();
		AddShadower(CachedInputs());
		AddShadower(RebuildInputs());
		ShadowClipmapPassInputs broken{ CachedInputs() };
		broken.debugSkipStaticRedraw = true;
		AddShadower(broken);
		const Vector3f camera{ 0.2f, 1.7f, 3.0f };
		for (uint32_t frame = 0; frame < 5; ++frame)
		{
			if (frame == 2)
			{
				// 以後キャッシュありの描き手も静的を描き直さない(汚れたタイルが無いので結果は変わらないはず)。
				_shadowers[0].inputs.debugSkipStaticRedraw = true;
			}
			const std::vector<ShadowMaps> maps{ RunFrame(camera, kSun) };
			const auto same{ CountDifferences(maps[0], maps[1]) };
			EXPECT_EQ(Sum(same), 0u) << "frame " << frame << " level0 " << same[0] << " level1 " << same[1]
				<< " level2 " << same[2] << " level3 " << same[3];
			EXPECT_GT(Sum(CountDifferences(maps[2], maps[1])), 100u) << "frame " << frame << " 負例(静的を描かない)が一致した = 検査が影を比べていない";
		}
		ShadowClipmapCache* const cache{ _shadowers[0].renderer->ClipmapCache() };
		ASSERT_NE(cache, nullptr);
		for (uint32_t slot = 0; slot < 4; ++slot)
		{
			EXPECT_TRUE(cache->IsStaticSlot(slot)) << "slot " << slot;
		}
	}

	// 静的な箱を動かす → 動的層へ(変わる前の境界を汚す)→ settleFrames 後に静的へ戻る(今の境界を汚す)。各フレームでビット一致。
	// 負例: 変わる前の境界を汚さない描き手は、古い影がキャッシュに残って違う。
	TEST_F(ShadowCacheGbvTest, MovingInstanceMatchesRebuild)
	{
		BuildDefaultScene();
		const MeshHandle mover{ AddBox(Vector3f{ -0.4f, 0.4f, 1.2f }, Vector3f{ 0.5f, 0.8f, 0.5f }) };
		AddShadower(CachedInputs());
		AddShadower(RebuildInputs());
		AddShadower(CachedInputs()); // 負例(故障はキャッシュができてから入れる)
		const Vector3f camera{ 0.2f, 1.7f, 3.0f };
		uint32_t brokenDifferences{ 0 };
		for (uint32_t frame = 0; frame < 9; ++frame)
		{
			if (frame == 1)
			{
				ASSERT_NE(_shadowers[2].renderer->ClipmapCache(), nullptr);
				_shadowers[2].renderer->ClipmapCache()->Faults().skipMoveInvalidation = true;
			}
			if (frame == 3)
			{
				_meshes->SetTransform(mover, Transform(Vector3f{ 0.9f, 0.4f, 0.2f }, Vector3f{ 0.5f, 0.8f, 0.5f }));
			}
			const std::vector<ShadowMaps> maps{ RunFrame(camera, kSun) };
			const auto same{ CountDifferences(maps[0], maps[1]) };
			EXPECT_EQ(Sum(same), 0u) << "frame " << frame << " level0 " << same[0] << " level1 " << same[1]
				<< " level2 " << same[2] << " level3 " << same[3];
			brokenDifferences += Sum(CountDifferences(maps[2], maps[1]));
			if (frame == 4)
			{
				EXPECT_FALSE(_shadowers[0].renderer->ClipmapCache()->IsStaticSlot(4)) << "動いた直後は動的層";
			}
		}
		EXPECT_TRUE(_shadowers[0].renderer->ClipmapCache()->IsStaticSlot(4)) << "settleFrames 後は静的層へ戻る";
		EXPECT_GT(brokenDifferences, 10u) << "負例(変わる前の境界を汚さない)が一致した = 移動の無効化を検査していない";
	}

	// 追加・削除・太陽の変化: 各フレームでビット一致。
	TEST_F(ShadowCacheTest, AddRemoveAndSunChangeMatchRebuild)
	{
		BuildDefaultScene();
		AddShadower(CachedInputs());
		AddShadower(RebuildInputs());
		const Vector3f camera{ 0.2f, 1.7f, 3.0f };
		MeshHandle added{};
		Vector3f sun{ kSun };
		for (uint32_t frame = 0; frame < 8; ++frame)
		{
			if (frame == 2)
			{
				added = _meshes->AcquireMesh(_box, { MakeDefaultBinding() }, Transform(Vector3f{ 1.1f, 0.3f, 0.9f }, Vector3f{ 0.4f, 0.6f, 0.4f }));
			}
			if (frame == 4)
			{
				_meshes->ReleaseMesh(added);
			}
			if (frame == 6)
			{
				sun = Vector3f{ -0.2f, -0.9f, 0.35f };
			}
			const std::vector<ShadowMaps> maps{ RunFrame(camera, sun) };
			const auto same{ CountDifferences(maps[0], maps[1]) };
			EXPECT_EQ(Sum(same), 0u) << "frame " << frame << " level0 " << same[0] << " level1 " << same[1]
				<< " level2 " << same[2] << " level3 " << same[3];
		}
	}

	// カメラを動かす(段 0 は 10 タイル以上・段 3 は 1 タイル以上スクロール)。古い窓の行列で描いたタイルが残るのでビット一致は
	// 求めない(S): 違うのは三角形の辺の上の少数の画素だけ。負例: スクロールで入ったタイルを汚さない描き手は大きく違う。
	TEST_F(ShadowCacheTest, CameraScrollMatchesRebuildUpToEdges)
	{
		BuildDefaultScene();
		AddShadower(CachedInputs());
		AddShadower(RebuildInputs());
		AddShadower(CachedInputs());
		Vector3f camera{ 0.2f, 1.7f, 3.0f };
		uint32_t brokenDifferences{ 0 };
		for (uint32_t frame = 0; frame < 7; ++frame)
		{
			if (frame == 1)
			{
				_shadowers[2].renderer->ClipmapCache()->Faults().skipScrollInvalidation = true;
			}
			if (frame >= 3)
			{
				camera = Vector3f{ 0.2f + 0.7f * static_cast<float>(frame - 2), 1.7f, 3.0f - 0.4f * static_cast<float>(frame - 2) };
			}
			const std::vector<ShadowMaps> maps{ RunFrame(camera, kSun) };
			for (uint32_t level = 0; level < ShadowOutput::kCascadeCount; ++level)
			{
				// 深度の差 4 ulp(2.5e-7)以下 = 丸め(2026-10-13 実測は全部 1 ulp)。被覆の変化(辺の上)は 1% 以内(実測 0)。
				const ScrollDifference diff{ ClassifyDifferences(maps[0][level], maps[1][level], 2.5e-7f) };
				EXPECT_LE(diff.coverage, kResolution * kResolution / 100) << "frame " << frame << " level " << level;
				if (diff.rounding + diff.coverage != 0)
				{
					std::printf("[ShadowCacheTest] scroll frame %u level %u: rounding %u (max %g) coverage %u\n", frame, level,
						diff.rounding, static_cast<double>(diff.maxRoundingDelta), diff.coverage);
				}
			}
			brokenDifferences += Sum(CountDifferences(maps[2], maps[1]));
		}
		EXPECT_GT(brokenDifferences, kResolution * kResolution / 20) << "負例(スクロールで入ったタイルを汚さない)が一致した";
	}
}

namespace zen
{
	namespace
	{
		/** 試験用の MaterialSystem / コレクションを持ち、キャッシュを 1 フレーム進める(描かない = 計画だけを見る)。 */
		struct ClassificationHarness final
		{
			rhi::Device& device;
			RenderGraphResourcePool& pool;
			MeshletScene& scene;
			MeshFeature& meshes;
			MaterialSystem materials;
			MaterialCollectionBuffer collections;
			ShadowClipmapCache cache;
			uint64_t frame{ 1 };

			ClassificationHarness(rhi::Device& inDevice, RenderGraphResourcePool& inPool, MeshletScene& inScene, MeshFeature& inMeshes)
				: device{ inDevice }, pool{ inPool }, scene{ inScene }, meshes{ inMeshes }, materials{ inDevice }, collections{ inDevice },
				cache{ inDevice }
			{
			}

			ShadowClipmapCache::FramePlan Step()
			{
				scene.Update(meshes);
				RenderGraph graph{ device, pool };
				materials.Flush(graph);
				ShadowClipmapCache::FrameInputs inputs{};
				inputs.scene = &scene;
				inputs.materials = &materials;
				inputs.collections = &collections;
				inputs.cameraPosition = Vector3f{ 0.2f, 1.7f, 3.0f };
				inputs.lightDirection = kSun;
				inputs.settings.resolution = kResolution;
				inputs.settings.distance = kShadowDistance;
				inputs.frameIndex = frame++;
				inputs.settleFrames = 2;
				ShadowClipmapCache::FramePlan plan{ cache.BeginFrame(graph, inputs) };
				graph.Compile();
				device.WaitCpu(graph.Execute());
				meshes.EndFrame();
				return plan;
			}
		};

		[[nodiscard]] uint32_t DirtyTiles(const ShadowClipmapCache::FramePlan& plan)
		{
			uint32_t count{ 0 };
			for (const ShadowClipmapTileMask& mask : plan.dirty)
			{
				count += mask.Count();
			}
			return count;
		}
	}

	// 分類と無効化の契機(CPU の計画だけを見る。§4.1): Masked の静的なキャスターはパラメータブロックの版・コレクションの値の変化で
	// 描き直し、不透明は描き直さない。境界が同じ回転は「動いた」(動的層へ)。変化の記録を読み落としたら全段を捨てる。
	// 監視を外す故障(skipMaskInvalidation / skipLogOverflowRecovery)では汚れが出ない = 監視を消すと落ちる。
	TEST_F(ShadowCacheTest, ClassificationTracksMaterialsCollectionsTransformsAndLog)
	{
		ClassificationHarness harness{ *_device, *_pool, *_scene, *_meshes };
		const std::vector<std::byte> blockBytes(32, std::byte{ 1 });
		const uint32_t opaqueBlock{ harness.materials.RegisterBlock(Span<const std::byte>{ blockBytes.data(), blockBytes.size() }) };
		const uint32_t maskedBlock{ harness.materials.RegisterBlock(Span<const std::byte>{ blockBytes.data(), blockBytes.size() }) };
		const uint32_t collectionRegister{ harness.collections.Allocate(1) };

		MeshMaterialBinding opaque{ MakeDefaultBinding() };
		opaque.paramOffset = opaqueBlock;
		MeshMaterialBinding masked{ MakeDefaultBinding() };
		masked.paramOffset = maskedBlock;
		masked.masked = true;
		masked.visBufferMaskPipeline = masked.pipeline; // 計画だけを見る(描かない)ので PSO の中身は問わない
		const MeshHandle opaqueBox{ _meshes->AcquireMesh(_box, { opaque }, Transform(Vector3f{ -1.5f, 0.5f, 0.0f }, Vector3f{ 0.5f, 1.0f, 0.5f })) };
		const MeshHandle maskedBox{ _meshes->AcquireMesh(_box, { masked }, Transform(Vector3f{ 1.5f, 0.5f, 0.0f }, Vector3f{ 0.5f, 1.0f, 0.5f })) };
		_handles.push_back(opaqueBox);
		_handles.push_back(maskedBox);

		EXPECT_TRUE(harness.Step().fullInvalidate) << "最初のフレームは全段";
		for (uint32_t i = 0; i < 3; ++i)
		{
			(void)harness.Step(); // moved の消灯などの再適用が落ち着くまで
		}
		EXPECT_EQ(DirtyTiles(harness.Step()), 0u) << "何も変わらなければ汚れない";

		// 不透明のブロックの書き換え = 深度は変わらない = 汚さない。
		ASSERT_TRUE(harness.materials.UpdateBlock(opaqueBlock, Span<const std::byte>{ blockBytes.data(), blockBytes.size() }));
		EXPECT_EQ(harness.Step().dirtyAabbs, 0u) << "不透明のパラメータは深度に効かない";
		// Masked のブロックの書き換え = その箱だけを描き直す。
		ASSERT_TRUE(harness.materials.UpdateBlock(maskedBlock, Span<const std::byte>{ blockBytes.data(), blockBytes.size() }));
		{
			const ShadowClipmapCache::FramePlan plan{ harness.Step() };
			EXPECT_EQ(plan.dirtyAabbs, 1u) << "Masked のパラメータブロックの版が進んだら描き直す";
			EXPECT_GT(DirtyTiles(plan), 0u);
		}
		EXPECT_EQ(DirtyTiles(harness.Step()), 0u);
		// コレクション: 同じ値の書き直しは汚さない / 値が変わったら Masked だけ描き直す。
		const float zeros[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		harness.collections.Write(collectionRegister, Span<const float>{ zeros, 4 });
		EXPECT_EQ(harness.Step().dirtyAabbs, 0u) << "同じ値の書き直し";
		const float values[4]{ 0.5f, 0.0f, 0.0f, 0.0f };
		harness.collections.Write(collectionRegister, Span<const float>{ values, 4 });
		EXPECT_EQ(harness.Step().dirtyAabbs, 1u) << "コレクションの値が変わったら Masked の静的なキャスターを描き直す";

		// 故障: 監視を外すと汚れない(上の 2 つの検査が監視を見ている保証)。
		harness.cache.Faults().skipMaskInvalidation = true;
		const float values2[4]{ 0.75f, 0.0f, 0.0f, 0.0f };
		harness.collections.Write(collectionRegister, Span<const float>{ values2, 4 });
		EXPECT_EQ(harness.Step().dirtyAabbs, 0u);
		harness.cache.Faults().skipMaskInvalidation = false;

		// 境界が同じ回転(箱を Y 軸まわりに 180 度)= 動いた = 動的層へ。変わる前の境界を汚す(Codex 実装レビュー 1 巡目)。
		const uint32_t opaqueSlot{ 0 };
		ASSERT_TRUE(harness.cache.IsStaticSlot(opaqueSlot));
		_meshes->SetTransform(opaqueBox, Matrix44f::FromColumns(Vector4f{ -0.5f, 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, 1.0f, 0.0f, 0.0f },
			Vector4f{ 0.0f, 0.0f, -0.5f, 0.0f }, Vector4f{ -1.5f, 0.5f, 0.0f, 1.0f }));
		{
			const ShadowClipmapCache::FramePlan plan{ harness.Step() };
			EXPECT_FALSE(harness.cache.IsStaticSlot(opaqueSlot)) << "transform が変わったら境界が同じでも動的層";
			EXPECT_EQ(plan.dirtyAabbs, 1u) << "変わる前の境界を汚す";
		}
		for (uint32_t i = 0; i < 3; ++i)
		{
			(void)harness.Step();
		}
		EXPECT_TRUE(harness.cache.IsStaticSlot(opaqueSlot)) << "settleFrames 動かなければ静的へ戻る";

		// 変化の記録の読み落とし: 上限を小さくして 1 フレームに何度も動かす = 数え直して全段を捨てる。
		_scene->SetChangeLogLimitForTest(4);
		for (uint32_t i = 0; i < 8; ++i)
		{
			_meshes->SetTransform(maskedBox, Transform(Vector3f{ 1.5f + 0.01f * static_cast<float>(i), 0.5f, 0.0f }, Vector3f{ 0.5f, 1.0f, 0.5f }));
			_scene->Update(*_meshes);
		}
		{
			const ShadowClipmapCache::FramePlan plan{ harness.Step() };
			EXPECT_TRUE(plan.logOverflowed);
			EXPECT_TRUE(plan.fullInvalidate) << "読み落としたら全段を捨てる";
		}
		harness.cache.Faults().skipLogOverflowRecovery = true;
		for (uint32_t i = 0; i < 8; ++i)
		{
			_meshes->SetTransform(maskedBox, Transform(Vector3f{ 1.6f + 0.01f * static_cast<float>(i), 0.5f, 0.0f }, Vector3f{ 0.5f, 1.0f, 0.5f }));
			_scene->Update(*_meshes);
		}
		EXPECT_FALSE(harness.Step().fullInvalidate) << "故障(数え直さない)では全段を捨てない = 上の検査は復旧を見ている";
	}

	// ページ常駐の変化(§4.3): 根だけで描いた静的なキャッシュの後に全ページを常駐させる → 形が変わったメッシュの静的なインスタンスを
	// 描き直す = 各フレームでビット一致。負例: 常駐の変化で汚さない描き手は、根の形の影がキャッシュに残って違う。
	TEST_F(ShadowCacheTest, PagedMeshResidencyChangeMatchesRebuild)
	{
		const zen::test::TempDirectory scratch{ "ZenShadowCachePaged" };
		RenderMeshData grid{ MakeBumpyGrid(64) };
		BuildMeshlets(grid);
		const std::filesystem::path file{ scratch / "paged.znasset" };
		MeshWriteOptions writeOptions{};
		writeOptions.enableStreaming = true;
		writeOptions.streamingRootBudgetBytes = 8u * 1024u;
		ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), grid, writeOptions));
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		ASSERT_TRUE(loaded.view.streaming.paged) << "前提: ページ化される";
		std::vector<std::byte> pageData{};
		ASSERT_TRUE(ReadAssetBulkChunk(file.u8string().c_str(), loaded.pageChunk, pageData));

		MeshStreamer::Config config{};
		config.rootPoolBytes = 1ull << 20;
		config.pagePoolBytes = 64ull * MeshStreamer::kSlotBytes;
		config.pageTableCapacity = 4096;
		config.requestCapacity = 4096;
		_streamer = std::make_unique<MeshStreamer>(*_device, config);
		ASSERT_TRUE(_streamer->IsAvailable());
		std::string error;
		_paged = StaticMeshRenderResource::CreatePaged(*_device, *_uploads, *_streamer, loaded.view,
			std::make_shared<MemoryPageSource>(pageData), &error, u8"ShadowCachePagedGrid");
		ASSERT_TRUE(_paged.IsValid()) << error;
		_uploads->Flush();
		_scene = std::make_unique<MeshletScene>(*_device, _streamer.get());

		AddBox(Vector3f{ 0.0f, -0.05f, 0.0f }, Vector3f{ 16.0f, 0.1f, 16.0f });
		_handles.push_back(_meshes->AcquireMesh(_paged, { MakeDefaultBinding() }, Transform(Vector3f{ -0.8f, 0.0f, 0.5f }, Vector3f{ 0.05f, 0.25f, 0.05f })));
		_handles.push_back(_meshes->AcquireMesh(_paged, { MakeDefaultBinding() }, Transform(Vector3f{ 1.6f, 0.0f, -1.2f }, Vector3f{ 0.04f, 0.3f, 0.04f })));

		AddShadower(CachedInputs());
		AddShadower(RebuildInputs());
		AddShadower(CachedInputs());
		const Vector3f camera{ 0.2f, 1.7f, 3.0f };
		uint32_t brokenDifferences{ 0 };
		uint64_t residencyBefore{ 0 };
		for (uint32_t frame = 0; frame < 14; ++frame)
		{
			if (frame == 1)
			{
				_shadowers[2].renderer->ClipmapCache()->Faults().skipStreamingInvalidation = true;
			}
			if (frame == 4)
			{
				residencyBefore = _streamer->ResidencyChangeSequence();
				ASSERT_TRUE(ConsoleRegistry::Get().ExecuteWithStatus(u8"r.MeshStreaming.ForceAllResident 1").succeeded);
			}
			const std::vector<ShadowMaps> maps{ RunFrame(camera, kSun) };
			const auto same{ CountDifferences(maps[0], maps[1]) };
			EXPECT_EQ(Sum(same), 0u) << "frame " << frame << " level0 " << same[0] << " level1 " << same[1]
				<< " level2 " << same[2] << " level3 " << same[3];
			brokenDifferences += Sum(CountDifferences(maps[2], maps[1]));
		}
		EXPECT_TRUE(ConsoleRegistry::Get().ExecuteWithStatus(u8"r.MeshStreaming.ForceAllResident 0").succeeded);
		EXPECT_GT(_streamer->ResidencyChangeSequence(), residencyBefore) << "前提: ページの常駐が変わった";
		EXPECT_GT(brokenDifferences, 0u) << "負例(常駐の変化で汚さない)が一致した = 常駐の無効化を検査していない";
	}
}
