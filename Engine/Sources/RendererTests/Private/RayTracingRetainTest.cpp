#include <ZnRenderCore/ShaderConstantSlot.h>
#include "Debug/DebugViewPass.h"
#include "TestCVars.h"
#include "TestGiScenes.h"
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZenTesting/TempDirectory.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// RT シーンの据え置き(r.RayTracing.Retain。Docs/Design/RayTracing.md §1.2)を実 GPU で確かめる。
// 同じ操作の列を「据え置きあり」と「毎回作り直す(r.RayTracing.Retain 0)」で 2 回流し、毎フレームの RT 検証ビュー(RtAlbedo と
// RtInstance の全画素)が一致することと、変化の無いフレームだけが据え置かれたことを見る。変化 = 移動・解除・追加・マテリアルの
// 差し替え・hot reload の Invalidate・面の焼き上がり・BLAS の詰め直し・根ブロックの公開・ゲートを閉じた後の再開。
// GPU-based validation を付けたデバイスで撃つ(据え置いた TLAS が破棄済みの BLAS を指すと検証が拾う)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 64 };

		/** z 位置 depth の四角形(XY が ±0.5、法線 -Z、UV 0..1)。 */
		RenderMeshData MakeQuadMesh(const float depth)
		{
			RenderMeshData mesh{};
			const float corners[4][2]{ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { -0.5f, 0.5f }, { 0.5f, 0.5f } };
			for (const auto& c : corners)
			{
				StaticMeshVertex v{};
				v.position[0] = c[0];
				v.position[1] = c[1];
				v.position[2] = depth;
				v.normal[2] = -1.0f;
				v.uv[0] = c[0] + 0.5f;
				v.uv[1] = 0.5f - c[1];
				v.tangent[0] = 1.0f;
				v.tangent[3] = 1.0f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 2, 1, 1, 2, 3 };
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, depth };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, depth };
			return mesh;
		}

		/** 起伏付きグリッド(cells×cells。XY 平面・法線 -Z)。ページ化できる大きさのメッシュ。 */
		RenderMeshData MakeBumpyGrid(const uint32_t cells)
		{
			RenderMeshData mesh{};
			const float half{ static_cast<float>(cells) * 0.5f };
			for (uint32_t y = 0; y <= cells; ++y)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = (static_cast<float>(x) - half) * 0.1f;
					v.position[1] = (static_cast<float>(y) - half) * 0.1f;
					v.position[2] = 0.5f + 0.15f * std::sin(static_cast<float>(x) * 0.6f) * std::cos(static_cast<float>(y) * 0.6f);
					v.normal[2] = -1.0f;
					mesh.vertices.push_back(v);
				}
			}
			const auto at{ [&](uint32_t x, uint32_t y) { return y * (cells + 1) + x; } };
			for (uint32_t y = 0; y < cells; ++y)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ at(x, y) }, i10{ at(x + 1, y) }, i01{ at(x, y + 1) }, i11{ at(x + 1, y + 1) };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{
				.firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -half * 0.1f, -half * 0.1f, 0.3f };
			mesh.boundsMax = Vector3f{ half * 0.1f, half * 0.1f, 0.7f };
			return mesh;
		}

		/** 平行移動 + 一様拡大の変換。 */
		[[nodiscard]] Matrix44f Place(const float x, const float y, const float scale)
		{
			return Matrix44f::FromScaleRotationTranslation(Vector3f{ scale, scale, scale }, Quaternion::Identity, Vector3f{ x, y, 0.0f });
		}

		/** 1 フレームの結果(RT 検証ビューの全画素 BGRA8 と統計)。 */
		struct FrameResult final
		{
			std::string label{};
			bool ready{ false };
			RayTracingScene::Stats stats{};
			size_t blasCount{ 0 };
			uint32_t shadeTableSrv{ 0xFFFFFFFFu };
			std::vector<uint8_t> albedo{};
			std::vector<uint8_t> instance{};
		};

		/** 2 枚の画の差(全画素・全チャンネルの最大)。大きさが違えば 255。 */
		[[nodiscard]] uint32_t MaxDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
		{
			if (a.size() != b.size())
			{
				return 255;
			}
			uint32_t max{ 0 };
			for (size_t i{ 0 }; i < a.size(); ++i)
			{
				max = (std::max)(max, static_cast<uint32_t>(std::abs(static_cast<int32_t>(a[i]) - static_cast<int32_t>(b[i]))));
			}
			return max;
		}

		/** 焼いた面のテスト材質(Passes/RtSurfaceBakeTest.slang の RtSurfaceBakeTestParams と同じ 16B)。 */
		struct BakeParams final
		{
			float tint[3]{ 1.0f, 1.0f, 1.0f };
			float emissiveScale{ 0.0f };
		};

		/** ページを読まない読み出し元(常駐は根だけ)。 */
		class RootOnlyPageSource final : public IMeshPageSource
		{
		public:
			void Request(uint32_t, uint64_t, uint32_t) override {}
			[[nodiscard]] Poll TryTake(uint32_t, std::vector<std::byte>&) override { return Poll::Failed; }
			void Cancel(uint32_t) override {}
		};

		class RayTracingRetainTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				if (!_device->SupportsRayTracing())
				{
					GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_psoCache = std::make_unique<PsoCache>(*_device);
				_materialParams = _device->CreateBuffer({ .sizeInBytes = kMaterialParamsBytes,
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RtRetainParams" });
				ASSERT_TRUE(_materialParams.IsValid());
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				if (_materialParams.IsValid())
				{
					_device->DestroyBuffer(_materialParams);
				}
				_psoCache.reset();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; } // WARNING は最適化ヒントなので無視(既存の RendererTests と同じ)
					ADD_FAILURE() << text;
				}
			}

			/** 実行ごとにパラメータブロックの割り当てを最初から(2 回の実行で同じ paramOffset になる)。 */
			void ResetBlocks()
			{
				_nextBlockOffset = 0;
				std::memset(_device->GetMappedAddress(_materialParams), 0, kMaterialParamsBytes);
			}

			/** ベースカラーだけの結線(rgb 係数。テクスチャ無し)。 */
			[[nodiscard]] MeshMaterialBinding MakeColorBinding(const float r, const float g, const float b)
			{
				EXPECT_LE(_nextBlockOffset + kBlockBytes, kMaterialParamsBytes);
				auto* const base{ static_cast<uint8_t*>(_device->GetMappedAddress(_materialParams)) + _nextBlockOffset };
				const uint32_t noTexture{ 0xFFFFFFFFu };
				const float factor[3]{ r, g, b };
				std::memcpy(base + 0, &noTexture, sizeof(uint32_t));
				std::memcpy(base + 16, factor, sizeof(factor));
				MeshMaterialBinding binding{};
				binding.paramOffset = _nextBlockOffset;
				binding.rtBaseColor.valid = true;
				binding.rtBaseColor.textureRefOffset = 0;
				binding.rtBaseColor.factorOffset = 16;
				binding.rtBaseColor.factorComponentCount = 3;
				_nextBlockOffset += kBlockBytes;
				return binding;
			}

			/** 焼く CS を持つ結線(所在の解析は張らない = 焼く前の RT は灰)。 */
			[[nodiscard]] MeshMaterialBinding MakeBakedBinding(MaterialSystem& materials, MaterialShaderCache& shaderCache, const BakeParams& params)
			{
				MeshMaterialBinding binding{};
				binding.paramOffset = materials.RegisterBlock(Span<const std::byte>{ reinterpret_cast<const std::byte*>(&params), sizeof(params) });
				binding.rtSurfaceBakePipeline = shaderCache.GetOrCreate("CsRtSurfaceBakeTest",
					_shaders->GetBytecode("Passes.RtSurfaceBakeTest", "CsRtSurfaceBakeTest"), MaterialVertexPath::SurfaceBake);
				return binding;
			}

			/** 1 フレームの描き方。 */
			struct FrameOptions final
			{
				MaterialSystem* bakeMaterials{ nullptr }; // 焼く CS が読むマテリアルバッファ(本番の CollectNode と同じく Update の前に Flush)
				bool skip{ false };                       // ゲートが閉じたフレーム(SkipFrame)
				bool publishRoots{ false };               // ページ化メッシュの根ブロックをプールへ置くパスを積む
			};

			/**
			* 1 フレーム: Device::BeginFrame → ストリーマのフレーム → (根の公開)→ rayTracing.Update(または SkipFrame)→ RT 検証ビュー
			* (RtAlbedo と RtInstance)の全画素を読み戻す。
			*/
			[[nodiscard]] FrameResult Render(const char* label, RayTracingScene& rayTracing, RenderMeshSystem& meshSystem,
				const MeshFeature& meshes, const FrameOptions& options)
			{
				FrameResult result{};
				result.label = label;
				_device->BeginFrame();
				meshSystem.BeginFrame();
				_uploads->Flush();
				DebugViewPass debugView{ *_device, *_shaders, *_psoCache };

				// カメラ: z = -2 から +Z を見る(四角形は z >= 0.5 の正面)。
				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
				RenderView view{};
				view.SetDimensions(kSize, kSize);
				view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.1f));

				RenderGraph graph{ *_device, *_pool };
				if (options.publishRoots)
				{
					meshSystem.Streamer().AddUploadPasses(graph);
				}
				if (options.bakeMaterials != nullptr)
				{
					options.bakeMaterials->Flush(graph);
				}
				if (options.skip)
				{
					rayTracing.SkipFrame();
				}
				else
				{
					rayTracing.Update(graph, meshes);
				}
				result.ready = rayTracing.IsReady();
				result.stats = rayTracing.LastStats();
				result.blasCount = rayTracing.BlasCount();
				result.shadeTableSrv = rayTracing.ShadeTableSrv();
				if (!result.ready)
				{
					graph.Compile();
					_device->WaitCpu(graph.Execute());
					_device->EndFrame();
					_device->WaitIdle();
					return result;
				}

				DebugViewInputs inputs{};
				inputs.tlasSrv = rayTracing.TlasSrv();
				inputs.shadeTableSrv = rayTracing.ShadeTableSrv();
				inputs.shadeTableOffset = rayTracing.ShadeTableOffsetBytes();
				const rhi::BufferDesc materialParamsDesc{ .sizeInBytes = kMaterialParamsBytes,
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload };
				inputs.materials = MaterialBufferRef{
					.handle = graph.ImportBuffer(u8"RtRetainParams", _materialParams, materialParamsDesc,
						rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel),
					.srvIndex = _device->GetSrvIndex(_materialParams) };
				const RGTextureHandle albedo{ debugView.AddPass(graph, inputs, kSize, kSize, DebugViewMode::RtAlbedo, 1.0f, 0.1f, view) };
				const RGTextureHandle instance{ debugView.AddPass(graph, inputs, kSize, kSize, DebugViewMode::RtInstance, 1.0f, 0.1f, view) };

				// B8G8R8A8 64x64 = 行 256B ちょうど。2 枚を 1 本の読み戻しへ並べる。
				constexpr uint64_t kImageBytes{ static_cast<uint64_t>(kSize) * 256 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kImageBytes * 2,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RtRetainReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"RtRetainReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kImageBytes * 2, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData
				{
					RGTextureSRV albedo{};
					RGTextureSRV instance{};
				};
				graph.AddComputePass<CopyData>(u8"RtRetainCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.albedo = builder.Read(graph.CreateSRV(albedo), rhi::PipelineAccess::CopySrc);
						data.instance = builder.Read(graph.CreateSRV(instance), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, albedo, instance](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(albedo), 0, 0);
						ctx.CopyTextureToBuffer(readback, kImageBytes, registry.GetTexture(instance), 0, 0);
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());

				const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				result.albedo.assign(bytes, bytes + kImageBytes);
				result.instance.assign(bytes + kImageBytes, bytes + kImageBytes * 2);
				_device->DestroyBuffer(readback);
				_device->EndFrame();
				_device->WaitIdle();
				return result;
			}

			/** 2 回の実行の毎フレームの画が一致し、作り直しの側は 1 フレームも据え置いていない。 */
			static void ExpectSameFrames(const std::vector<FrameResult>& retained, const std::vector<FrameResult>& rebuilt)
			{
				ASSERT_EQ(retained.size(), rebuilt.size());
				for (size_t i{ 0 }; i < retained.size(); ++i)
				{
					const FrameResult& a{ retained[i] };
					const FrameResult& b{ rebuilt[i] };
					EXPECT_EQ(a.ready, b.ready) << a.label;
					EXPECT_FALSE(b.stats.retained) << b.label << ": r.RayTracing.Retain 0 で据え置いた";
					EXPECT_EQ(a.stats.instanceCount, b.stats.instanceCount) << a.label;
					EXPECT_EQ(a.stats.shadeEntryCount, b.stats.shadeEntryCount) << a.label;
					EXPECT_EQ(a.stats.alphaTestedInstanceCount, b.stats.alphaTestedInstanceCount) << a.label;
					EXPECT_EQ(a.stats.unbakedSurfaceCount, b.stats.unbakedSurfaceCount) << a.label;
					EXPECT_EQ(MaxDiff(a.albedo, b.albedo), 0u) << a.label << ": RtAlbedo が作り直しと一致しない(据え置き=" << a.stats.retained << ")";
					EXPECT_EQ(MaxDiff(a.instance, b.instance), 0u) << a.label << ": RtInstance が作り直しと一致しない(据え置き=" << a.stats.retained << ")";
				}
			}

			/** label のフレーム(同じ label が複数あれば全部)が据え置かれたか(expected)。 */
			static void ExpectRetained(const std::vector<FrameResult>& frames, const char* label, const bool expected)
			{
				uint32_t found{ 0 };
				for (size_t i{ 0 }; i < frames.size(); ++i)
				{
					const FrameResult& frame{ frames[i] };
					if (frame.label == label)
					{
						++found;
						EXPECT_EQ(frame.stats.retained, expected) << label << "(" << (i + 1) << " フレーム目)"
							<< (expected ? ": 変化が無いのに作り直した" : ": 変化があるのに据え置いた");
					}
				}
				EXPECT_GT(found, 0u) << "フレーム " << label << " がありません";
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] GpuUploadManager& Uploads() { return *_uploads; }
			[[nodiscard]] ShaderLibrary& Shaders() { return *_shaders; }

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<PsoCache> _psoCache{};
			static constexpr uint32_t kMaterialParamsBytes{ 4096 };
			static constexpr uint32_t kBlockBytes{ 32 };
			rhi::BufferHandle _materialParams{};
			uint32_t _nextBlockOffset{ 0 };
		};
	}

	// 移動・マテリアルの差し替え・解除・追加・面の焼き上がり・hot reload の Invalidate・BLAS の詰め直し・ゲートの再開のフレームは
	// 作り直し、変化の無いフレームは据え置く。毎フレームの画は毎回作り直す実行と一致する。据え置きが kBlasRetireTicks を超えて
	// 続いても、使っている BLAS は回収されない。
	TEST_F(RayTracingRetainTest, RetainedFramesMatchFullRebuild)
	{
		const RenderMeshData quadNear{ MakeQuadMesh(0.5f) };
		const RenderMeshData quadFar{ MakeQuadMesh(1.0f) };
		const Guid idA{ Guid::Generate() };
		const Guid idB{ Guid::Generate() };
		const Guid idC{ Guid::Generate() };
		constexpr uint32_t kSteadyFrames{ 10 };
		static_assert(kSteadyFrames > RenderMeshSystem::kBlasRetireTicks);

		const auto runSequence = [&](const bool retain) -> std::vector<FrameResult>
		{
			ScopedCVars cvars{};
			EXPECT_TRUE(cvars.Set(u8"r.RayTracing.Retain", retain ? u8"1" : u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RtSurfaceBake", u8"1"));
			ResetBlocks();
			std::vector<FrameResult> frames{};
			{
				MaterialSystem materials{ Device() };
				MaterialShaderCache shaderCache{ Device(), Shaders() };
				RtSurfaceBakeCache bake{ Device(), Shaders(), materials };
				RenderMeshSystem meshSystem{ Device(), Uploads() };
				RayTracingScene rayTracing{ Device(), meshSystem };
				rayTracing.SetSurfaceBake(&bake);
				MeshFeature meshes{ Device() };
				const auto frame = [&](const char* label, const FrameOptions& options = FrameOptions{})
				{
					FrameOptions withBake{ options };
					withBake.bakeMaterials = &materials;
					frames.push_back(Render(label, rayTracing, meshSystem, meshes, withBake));
				};

				const StaticMeshRenderResource* meshA{ meshSystem.Resolve(RenderAssetKey{ idA, 1 }, quadNear.View()) };
				const StaticMeshRenderResource* meshB{ meshSystem.Resolve(RenderAssetKey{ idB, 1 }, quadFar.View()) };
				EXPECT_TRUE(meshA != nullptr && meshB != nullptr);
				if (meshA == nullptr || meshB == nullptr)
				{
					return frames;
				}
				const MeshHandle handleA{ meshes.AcquireMesh(*meshA, { MakeColorBinding(1.0f, 0.0f, 0.0f) }, Place(-0.25f, 0.0f, 0.5f)) };
				const MeshHandle handleB{ meshes.AcquireMesh(*meshB, { MakeColorBinding(0.0f, 1.0f, 0.0f) }, Place(0.0f, 0.0f, 4.0f)) };
				frame("initial");
				frame("compact"); // ビルドを GPU が終えた = 詰め直す
				for (uint32_t i{ 0 }; i < kSteadyFrames; ++i)
				{
					frame(i + 1 == kSteadyFrames ? "steady-last" : "steady");
				}

				meshes.SetTransform(handleA, Place(0.2f, 0.1f, 0.5f));
				frame("move");
				frame("after-move");

				meshes.SetMesh(handleA, *meshA, { MakeColorBinding(0.0f, 0.0f, 1.0f) });
				frame("material");
				frame("after-material");

				meshes.ReleaseMesh(handleA);
				frame("release");
				frame("after-release");

				const StaticMeshRenderResource* meshC{ meshSystem.Resolve(RenderAssetKey{ idC, 1 }, quadNear.View()) };
				EXPECT_NE(meshC, nullptr);
				MeshHandle handleC{ meshes.AcquireMesh(*meshC, { MakeColorBinding(1.0f, 1.0f, 0.0f) }, Place(0.25f, -0.2f, 0.4f)) };
				frame("add");
				frame("add-compact");
				frame("after-add");

				meshes.SetMesh(handleB, *meshB, { MakeBakedBinding(materials, shaderCache, BakeParams{ .tint = { 1.0f, 0.5f, 0.25f } }) });
				frame("bake-bind");    // 焼く前(灰)。このフレームの Record が焼く
				frame("bake-landed");  // 焼き上がり = 表が焼いた面を指す
				frame("after-bake");

				// hot reload: C の実体を retire(BLAS は即時破棄)。結線し直す前の 1 フレーム(実体は DrainRetired まで生きている)。
				EXPECT_TRUE(meshSystem.Invalidate(idC));
				frame("invalidate");
				const StaticMeshRenderResource* meshC2{ meshSystem.Resolve(RenderAssetKey{ idC, 2 }, quadNear.View()) };
				EXPECT_NE(meshC2, nullptr);
				meshes.SetMesh(handleC, *meshC2, { MakeColorBinding(1.0f, 1.0f, 0.0f) });
				Device().WaitIdle();
				meshSystem.DrainRetired();
				frame("rebind");
				frame("rebind-compact");
				frame("after-rebind");

				frame("gate-closed", FrameOptions{ .skip = true });
				frame("reopened");
				frame("after-reopen");

				meshes.ReleaseMesh(handleB);
				meshes.ReleaseMesh(handleC);
				Device().WaitIdle();
			}
			return frames;
		};

		const std::vector<FrameResult> rebuilt{ runSequence(false) };
		const std::vector<FrameResult> retained{ runSequence(true) };
		ExpectSameFrames(retained, rebuilt);

		// 前提: 各段の画が実際に変わっている(全部が同じ画で一致したのではない)。
		const auto find = [&](const char* label) -> const FrameResult&
		{
			for (const FrameResult& frame : retained)
			{
				if (frame.label == label)
				{
					return frame;
				}
			}
			return retained.front();
		};
		EXPECT_GT(MaxDiff(find("steady-last").albedo, find("move").albedo), 16u) << "前提: 移動で画が変わる";
		EXPECT_GT(MaxDiff(find("after-move").albedo, find("material").albedo), 16u) << "前提: マテリアルの差し替えで画が変わる";
		EXPECT_GT(MaxDiff(find("after-material").albedo, find("release").albedo), 16u) << "前提: 解除で画が変わる";
		EXPECT_GT(MaxDiff(find("after-release").albedo, find("add").albedo), 16u) << "前提: 追加で画が変わる";
		EXPECT_GT(MaxDiff(find("bake-bind").albedo, find("bake-landed").albedo), 16u) << "前提: 焼き上がりで画が変わる";
		EXPECT_EQ(find("bake-bind").stats.unbakedSurfaceCount, 1u) << "前提: 結線したフレームは未焼き";
		EXPECT_EQ(find("bake-landed").stats.unbakedSurfaceCount, 0u) << "前提: 次のフレームは焼けている";
		EXPECT_EQ(find("compact").stats.blasCompactCount, 2u) << "前提: 2 フレーム目に詰め直す";

		// 変化の無いフレームだけが据え置かれた。
		for (const char* label : { "initial", "compact", "move", "material", "release", "add", "add-compact", "bake-bind", "bake-landed",
			"invalidate", "rebind", "rebind-compact", "reopened" })
		{
			ExpectRetained(retained, label, false);
		}
		for (const char* label : { "steady", "steady-last", "after-move", "after-material", "after-release", "after-add", "after-bake",
			"after-rebind", "after-reopen" })
		{
			ExpectRetained(retained, label, true);
		}
		// シェーディング表の常駐バッファ: 据え置いている間は同じスロットを読ませ続ける(Touch の効き目は TouchKeepsSlotFromReuse)。
		EXPECT_EQ(find("steady").shadeTableSrv, find("steady-last").shadeTableSrv) << "据え置いている間に表のスロットが変わった";
		// 据え置きが回収の猶予(kBlasRetireTicks)を超えて続いても、TLAS が使う BLAS は回収されない。
		EXPECT_EQ(find("steady-last").blasCount, 2u) << "据え置いている間に使用中の BLAS が回収された";
	}

	// 書き直さずに読ませ続けるスロット(Touch)は、MaxFramesInFlight 以内に次の Upload が来ても上書きされない(据え置いた表の読み中に
	// 作り直しの表を書かない)。テストの描画は毎フレーム GPU を待つので画では出ない = スロットの選び方を直接見る。
	TEST_F(RayTracingRetainTest, TouchKeepsSlotFromReuse)
	{
		TGpuUploadArray<RayTracingScene::ShadeEntry> table{ Device() };
		const RayTracingScene::ShadeEntry entry{};
		const auto advance = [&]()
		{
			Device().BeginFrame();
			Device().EndFrame();
		};
		advance();
		table.Upload(&entry, 1);
		const uint32_t first{ table.Srv() };
		for (uint32_t i{ 0 }; i < 2 * rhi::MaxFramesInFlight; ++i)
		{
			advance();
			table.Touch(); // このフレームも同じスロットを読ませる
		}
		table.Upload(&entry, 1); // 直前のフレームまで GPU に読ませたスロットは使えない
		EXPECT_NE(table.Srv(), first) << "Touch したスロットへ、読み終わる前に書いた";

		// 前提(Touch しなければ同じスロットを使い回す = この検査に検出力がある)。
		TGpuUploadArray<RayTracingScene::ShadeEntry> untouched{ Device() };
		untouched.Upload(&entry, 1);
		const uint32_t untouchedFirst{ untouched.Srv() };
		for (uint32_t i{ 0 }; i < 2 * rhi::MaxFramesInFlight; ++i)
		{
			advance();
		}
		untouched.Upload(&entry, 1);
		EXPECT_EQ(untouched.Srv(), untouchedFirst) << "前提: 読み終えたスロットは使い回す";
		Device().WaitIdle();
	}

	// RayTracingScene が据え置いている間 Touch を呼ぶ: 表を 1 スロットだけ書いたシーン(BLAS は別のシーンが詰め直し済み = 2 フレーム目の
	// 作り直しが無い)を MaxFramesInFlight より長く据え置いてから作り直すと、据え置きの間に読ませていたスロットとは別へ書く。
	TEST_F(RayTracingRetainTest, RetainedSceneKeepsTableSlotAlive)
	{
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.RayTracing.Retain", u8"1"));
		ResetBlocks();
		const RenderMeshData quadData{ MakeQuadMesh(0.5f) };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		const StaticMeshRenderResource* const quad{ meshSystem.Resolve(RenderAssetKey{ Guid::Generate(), 1 }, quadData.View()) };
		ASSERT_NE(quad, nullptr);
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(*quad, { MakeColorBinding(1.0f, 0.0f, 0.0f) }, Place(0.0f, 0.0f, 1.0f)) };
		{
			RayTracingScene warmUp{ Device(), meshSystem }; // BLAS のビルドと詰め直しを済ませる
			(void)Render("warm-build", warmUp, meshSystem, meshes, FrameOptions{});
			(void)Render("warm-compact", warmUp, meshSystem, meshes, FrameOptions{});
		}
		RayTracingScene rayTracing{ Device(), meshSystem };
		const FrameResult built{ Render("build", rayTracing, meshSystem, meshes, FrameOptions{}) };
		ASSERT_FALSE(built.stats.retained);
		ASSERT_EQ(built.stats.blasCompactCount, 0u) << "前提: 詰め直し済みの BLAS を使う(2 フレーム目に作り直さない)";
		for (uint32_t i{ 0 }; i < 2 * rhi::MaxFramesInFlight; ++i)
		{
			const FrameResult steady{ Render("steady", rayTracing, meshSystem, meshes, FrameOptions{}) };
			ASSERT_TRUE(steady.stats.retained) << "前提: 据え置く";
			ASSERT_EQ(steady.shadeTableSrv, built.shadeTableSrv);
		}
		meshes.SetTransform(handle, Place(0.1f, 0.0f, 1.0f));
		const FrameResult moved{ Render("move", rayTracing, meshSystem, meshes, FrameOptions{}) };
		EXPECT_FALSE(moved.stats.retained);
		EXPECT_NE(moved.shadeTableSrv, built.shadeTableSrv) << "据え置きの間 GPU に読ませていた表のスロットへ、読み終わる前に書いた(Touch が無い)";
		meshes.ReleaseMesh(handle);
		Device().WaitIdle();
	}

	// ページ化メッシュの根ブロックが公開されたフレームに作り直し(それまでの据え置きでは載らない)、画は作り直しの実行と一致する。
	TEST_F(RayTracingRetainTest, RootPublishRebuildsRetainedScene)
	{
		RenderMeshData gridData{ MakeBumpyGrid(48) };
		BuildMeshlets(gridData);
		const zen::test::TempDirectory scratch{ "ZenRtRetainPaged" };
		const std::filesystem::path file{ scratch / "paged.znasset" };
		MeshWriteOptions writeOptions{};
		writeOptions.enableStreaming = true;
		writeOptions.streamingRootBudgetBytes = 8u * 1024u;
		ASSERT_TRUE(WriteMeshAssetFile(file.u8string().c_str(), Guid::Generate(), gridData, writeOptions));
		LoadedRenderMesh loaded{};
		ASSERT_TRUE(ReadMeshAssetFile(file.u8string().c_str(), loaded));
		ASSERT_TRUE(loaded.view.streaming.paged) << "前提: ページ化される";
		const RenderMeshData quadFar{ MakeQuadMesh(1.0f) };
		const Guid gridId{ Guid::Generate() };
		const Guid quadId{ Guid::Generate() };

		const auto runSequence = [&](const bool retain) -> std::vector<FrameResult>
		{
			ScopedCVars cvars{};
			EXPECT_TRUE(cvars.Set(u8"r.RayTracing.Retain", retain ? u8"1" : u8"0"));
			ResetBlocks();
			std::vector<FrameResult> frames{};
			{
				RenderMeshSystem meshSystem{ Device(), Uploads() };
				RayTracingScene rayTracing{ Device(), meshSystem };
				MeshFeature meshes{ Device() };
				const StaticMeshRenderResource* const quad{ meshSystem.Resolve(RenderAssetKey{ quadId, 1 }, quadFar.View()) };
				const StaticMeshRenderResource* const grid{ meshSystem.Resolve(RenderAssetKey{ gridId, 1 }, loaded.view,
					std::make_shared<RootOnlyPageSource>()) };
				EXPECT_TRUE(quad != nullptr && grid != nullptr);
				if (quad == nullptr || grid == nullptr)
				{
					return frames;
				}
				EXPECT_TRUE(grid->IsPaged());
				const MeshHandle quadHandle{ meshes.AcquireMesh(*quad, { MakeColorBinding(0.0f, 1.0f, 0.0f) }, Place(0.0f, 0.0f, 4.0f)) };
				const MeshHandle gridHandle{ meshes.AcquireMesh(*grid, { MakeColorBinding(1.0f, 0.0f, 1.0f) }, Place(0.3f, 0.0f, 0.2f)) };
				const auto frame = [&](const char* label, const bool publish = false)
				{
					frames.push_back(Render(label, rayTracing, meshSystem, meshes, FrameOptions{ .publishRoots = publish }));
				};
				frame("initial");        // 根は未公開 = 四角形だけ
				frame("compact");
				frame("waiting");        // 据え置き(公開待ちを見張る)
				frame("upload", true);   // 根をプールへ置くパスを積む(公開は次のストリーマのフレームから)
				frame("published");      // 公開 = 作り直してグリッドを載せる
				frame("grid-compact");
				frame("after-publish");
				meshes.ReleaseMesh(quadHandle);
				meshes.ReleaseMesh(gridHandle);
				Device().WaitIdle();
			}
			return frames;
		};

		const std::vector<FrameResult> rebuilt{ runSequence(false) };
		const std::vector<FrameResult> retained{ runSequence(true) };
		ExpectSameFrames(retained, rebuilt);
		ASSERT_EQ(retained.size(), 7u);
		EXPECT_EQ(retained[2].stats.instanceCount, 1u) << "前提: 公開前はグリッドが載らない";
		EXPECT_EQ(retained[4].stats.instanceCount, 2u) << "前提: 公開のフレームにグリッドが載る";
		EXPECT_GT(MaxDiff(retained[3].albedo, retained[4].albedo), 16u) << "前提: 公開で画が変わる";
		ExpectRetained(retained, "waiting", true);
		ExpectRetained(retained, "upload", true);
		ExpectRetained(retained, "published", false);
		ExpectRetained(retained, "after-publish", true);
	}

	// 実パイプラインの RT 反射(r.Reflections.Mode 3): 据え置きの画が毎回作り直す実行と一致し、壁を動かしたフレームから映り込みが動く。
	TEST(RayTracingRetainPipeline, ReflectionsMatchFullRebuild)
	{
		struct Run final
		{
			std::vector<PipelineCapture> frames{};
			std::vector<bool> retained{};
		};
		const auto runSequence = [&](const char8_t* retain, Run& out) -> bool
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
				rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			if (device == nullptr || !device->SupportsRayTracing())
			{
				return false;
			}
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			RayTracingScene& rayTracing{ scene.GetRayTracingScene() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			EXPECT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.RayTracing.Retain", retain));
			EXPECT_TRUE(cvars.Set(u8"r.Reflections.Mode", u8"3"));
			EXPECT_TRUE(cvars.Set(u8"r.PathTracer", u8"0"));
			EXPECT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));

			GiBoxScene boxes{ system, scene };
			// 鏡の床と、カメラの視錐台の外の赤い壁(床に映る赤は RT の経路の寄与だけ)。
			boxes.AddBox(Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 40.0f, 1.0f, 40.0f }, 0.9f, 0.9f, 0.9f, /*roughness=*/0.0f, /*metallic=*/1.0f);
			const MeshHandle wall{ boxes.AddBox(Vector3f{ 0.0f, 20.0f, -2.5f }, Vector3f{ 40.0f, 40.0f, 1.0f }, 0.8f, 0.05f, 0.05f) };
			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			const Vector3f sunDir{ Vector3f{ 0.0f, -0.4f, -1.0f }.NormalizedOr(Vector3f{ 0.0f, -1.0f, 0.0f }) };
			sun.direction[0] = sunDir.GetX();
			sun.direction[1] = sunDir.GetY();
			sun.direction[2] = sunDir.GetZ();
			const DirectionalLightHandle sunHandle{ scene.GetDirectionalLightFeature().AcquireLight(sun, true) };
			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) };
			const PipelineCaptureDesc view{ MakeGiView(Vector3f{ 0.0f, 1.0f, 4.0f }, Quaternion::FromRotationX(-Math::Pi * 55.0f / 180.0f),
				Math::Pi * 40.0f / 180.0f, postProcess, 1) };
			uint64_t frameCounter{ 0 };
			const auto frame = [&]()
			{
				out.frames.push_back(CapturePipelineFrames(system, scene, pool, view, 1, frameCounter));
				out.retained.push_back(rayTracing.LastStats().retained);
			};
			for (uint32_t i{ 0 }; i < 4; ++i)
			{
				frame();
			}
			// 壁を視野の外の遠くへ動かす(床に映る赤が消える)。
			scene.GetMeshFeature().SetTransform(wall, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 40.0f, 40.0f, 1.0f }, Quaternion::Identity, Vector3f{ 100.0f, 20.0f, -2.5f }));
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				frame();
			}
			scene.GetDirectionalLightFeature().ReleaseLight(sunHandle);
			boxes.Release();
			return true;
		};

		Run rebuilt{};
		if (!runSequence(u8"0", rebuilt))
		{
			GTEST_SKIP() << "レイトレース対応の RHI デバイスを生成できません。";
		}
		Run retained{};
		ASSERT_TRUE(runSequence(u8"1", retained));
		ASSERT_EQ(retained.frames.size(), rebuilt.frames.size());
		for (size_t i{ 0 }; i < retained.frames.size(); ++i)
		{
			EXPECT_FALSE(rebuilt.retained[i]) << "r.RayTracing.Retain 0 で据え置いた(" << i << " フレーム目)";
			const PipelineCapture& a{ retained.frames[i] };
			const PipelineCapture& b{ rebuilt.frames[i] };
			ASSERT_EQ(a.bgra.size(), b.bgra.size());
			uint32_t max{ 0 };
			for (size_t p{ 0 }; p < a.bgra.size(); ++p)
			{
				max = (std::max)(max, static_cast<uint32_t>(std::abs(static_cast<int32_t>(a.bgra[p]) - static_cast<int32_t>(b.bgra[p]))));
			}
			std::printf("[rt retain] RT 反射 %zu フレーム目: 据え置き=%d 最大差 %u\n", i + 1, retained.retained[i] ? 1 : 0, max);
			EXPECT_LE(max, 2u) << (i + 1) << " フレーム目の RT 反射が毎回作り直す実行と一致しない";
		}
		// 定常のフレームは据え置き、壁を動かしたフレームは作り直す。
		EXPECT_TRUE(retained.retained[3]) << "変化の無い 4 フレーム目を作り直した";
		EXPECT_FALSE(retained.retained[4]) << "壁を動かしたフレームを据え置いた";
		EXPECT_TRUE(retained.retained[6]) << "動かした後の定常のフレームを作り直した";
		// 前提: 壁の移動で映り込みが変わる(据え置いたままなら赤が残る)。
		const LinearMean before{ MeanLinearRgb(retained.frames[3]) };
		const LinearMean after{ MeanLinearRgb(retained.frames[6]) };
		std::printf("[rt retain] 床の赤 前 %.5f / 後 %.5f\n", before.r, after.r);
		EXPECT_LT(after.r, before.r * 0.5) << "前提: 壁を動かすと床に映る赤が減る";
	}
}
