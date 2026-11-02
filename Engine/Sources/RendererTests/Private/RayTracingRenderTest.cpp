#include <ZnRenderCore/ShaderConstantSlot.h>
#include "Debug/DebugViewPass.h"
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

// RayTracingScene が作る TLAS を実 GPU で撃って検証する(RT 検証ビュー = DebugViewPass の RtInstance モードの画面中心の色)。
// - アルファテスト(Masked マテリアル): マスクのインスタンスだけ TLAS の ForceOpaque を外し、シェーダ(ZnShaders.Scene.RayTracing の
//   候補ループ)がマスクの所在(パラメータブロックのテクスチャ参照 × 動的係数 × 定数)を読んでしきい値と比べ、候補の採否を決める。
//   ブロックはテストが持つ upload バッファ(本番の MaterialSystem の共有バッファの代わり)。
// - スキンメッシュ: SkinningFeature の更新可能な BLAS を、初回はビルド・以後はスキン済み頂点で refit する。
// - コンパクション: 静的メッシュの BLAS をビルド後に必要量へ詰め直す。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 64 };

		/** z 位置 depth の四角形(XY が ±0.5、法線 -Z、UV 0..1)。 */
		RenderMeshData MakeQuadMesh(float depth)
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

		class RayTracingRenderTest : public ::testing::Test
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
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RtMaterialParams" });
				ASSERT_TRUE(_materialParams.IsValid());
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const std::unique_ptr<StaticMeshRenderResource>& mesh : _meshes)
				{
					mesh->Destroy(*_device);
				}
				for (const rhi::TextureHandle texture : _textures)
				{
					_device->DestroyTexture(texture);
				}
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

			/** 2x2 の RGBA8 テクスチャ(全テクセル同じアルファ)。 */
			[[nodiscard]] rhi::TextureHandle CreateAlphaTexture(uint8_t alpha)
			{
				const uint8_t texel[4]{ 200, 200, 200, alpha };
				uint8_t texels[16]{};
				for (uint32_t i{ 0 }; i < 4; ++i)
				{
					std::memcpy(texels + i * 4, texel, sizeof(texel));
				}
				return CreateTexture(texels);
			}

			/** 2x2 の RGBA8 UNORM テクスチャ(texels = 行優先 4 テクセル × RGBA)。 */
			[[nodiscard]] rhi::TextureHandle CreateTexture(const uint8_t (&texels)[16])
			{
				rhi::TextureCreateDesc desc{};
				desc.width = 2;
				desc.height = 2;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"RtAlphaTestTexture";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RtAlphaTestStaging" }) };
				auto* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t row{ 0 }; row < 2; ++row)
				{
					std::memcpy(mapped + static_cast<size_t>(row) * layout.rowPitchInBytes, texels + row * 8, 8);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst,
					.after = rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvPixel });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				_textures.push_back(texture);
				return texture;
			}

			/**
			* uv1 を渡すと全頂点の UV1 をその値にする(UV1 の所在の検証用。UV0 は 0..1)。color0 を渡すと全頂点の頂点カラー(RGBA8 リニア)を
			* その値にする(頂点カラーを掛ける所在の検証用)。
			*/
			[[nodiscard]] const StaticMeshRenderResource& CreateQuad(float depth, const float* uv1 = nullptr, const uint8_t* color0 = nullptr)
			{
				RenderMeshData mesh{ MakeQuadMesh(depth) };
				if (uv1 != nullptr || color0 != nullptr)
				{
					mesh.vertexAttributeFlags = (uv1 != nullptr ? kMeshVertexAttributeUv1 : 0u) | (color0 != nullptr ? kMeshVertexAttributeColor0 : 0u);
					mesh.vertexAttributes.resize(mesh.vertices.size());
					for (StaticMeshVertexAttributes& attributes : mesh.vertexAttributes)
					{
						if (uv1 != nullptr)
						{
							attributes.uv1[0] = uv1[0];
							attributes.uv1[1] = uv1[1];
						}
						if (color0 != nullptr)
						{
							std::memcpy(attributes.color0, color0, sizeof(attributes.color0));
						}
					}
				}
				// MeshFeature はメッシュをポインタで持つので、要素が動かないよう個別に確保する。
				_meshes.push_back(std::make_unique<StaticMeshRenderResource>(
					StaticMeshRenderResource::Create(*_device, *_uploads, std::move(mesh), u8"RtAlphaTestQuad")));
				return *_meshes.back();
			}

			/** マスクの所在の作り(ブロック = { +0 テクスチャ参照, +4 しきい値, +8 動的係数 })。 */
			struct MaskBlock final
			{
				uint32_t textureRef{ 0xFFFFFFFFu }; // パラメータブロックへ書く参照の値(0xFFFFFFFF = テクスチャ無し)
				float clipValue{ 0.5f };
				bool hasFactor{ false };
				float factor{ 1.0f };
				float constantScale{ 1.0f };
				uint8_t channel{ 3 };
			};

			/**
			* レイの当たりを決める結線。ブロックをパラメータバッファへ追記し、マスク(テクスチャ.a × 係数 × 定数)と
			* しきい値の所在を cook / ResMaterial が作るのと同じ形で張る。
			*/
			[[nodiscard]] MeshMaterialBinding MakeBinding(bool masked, const MaskBlock& block)
			{
				EXPECT_LE(_nextBlockOffset + kBlockBytes, kMaterialParamsBytes);
				auto* const base{ static_cast<uint8_t*>(_device->GetMappedAddress(_materialParams)) + _nextBlockOffset };
				std::memcpy(base + 0, &block.textureRef, sizeof(uint32_t));
				std::memcpy(base + 4, &block.clipValue, sizeof(float));
				std::memcpy(base + 8, &block.factor, sizeof(float));

				MeshMaterialBinding binding{};
				binding.masked = masked;
				binding.paramOffset = _nextBlockOffset;
				binding.rtOpacity.valid = true;
				binding.rtOpacity.textureRefOffset = 0;
				binding.rtOpacity.textureChannel = block.channel;
				binding.rtOpacity.factorOffset = block.hasFactor ? 8u : MaterialRtSourceBinding::kNone;
				binding.rtOpacity.factorComponentCount = static_cast<uint8_t>(block.hasFactor ? 1 : 0);
				binding.rtOpacity.constantScale[0] = block.constantScale;
				binding.rtClipValue.valid = true;
				binding.rtClipValue.factorOffset = 4;
				binding.rtClipValue.factorComponentCount = 1;
				binding.rtBaseColor.valid = true;
				binding.rtBaseColor.textureRefOffset = 0;
				_nextBlockOffset += kBlockBytes;
				return binding;
			}

			/** ベースカラーの所在の作り(ブロック = { +0 テクスチャ参照, +16 rgb 係数 })。 */
			struct ColorBlock final
			{
				uint32_t textureRef{ 0xFFFFFFFFu };
				uint8_t factorComponentCount{ 0 }; // 0 = 無し / 1 = スカラ(+16 の x)/ 3 = rgb
				float factor[3]{ 1.0f, 1.0f, 1.0f };
				float constantScale[3]{ 1.0f, 1.0f, 1.0f };
				uint8_t uvSet{ 0 };
			};

			/** ベースカラーだけの結線(不透明)。所在は cook / ResMaterial が作るのと同じ形。 */
			[[nodiscard]] MeshMaterialBinding MakeColorBinding(const ColorBlock& block)
			{
				EXPECT_LE(_nextBlockOffset + kBlockBytes, kMaterialParamsBytes);
				auto* const base{ static_cast<uint8_t*>(_device->GetMappedAddress(_materialParams)) + _nextBlockOffset };
				std::memcpy(base + 0, &block.textureRef, sizeof(uint32_t));
				std::memcpy(base + 16, block.factor, sizeof(block.factor));
				MeshMaterialBinding binding{};
				binding.paramOffset = _nextBlockOffset;
				binding.rtBaseColor.valid = true;
				binding.rtBaseColor.textureRefOffset = 0;
				binding.rtBaseColor.uvSet = block.uvSet;
				binding.rtBaseColor.factorOffset = block.factorComponentCount != 0 ? 16u : MaterialRtSourceBinding::kNone;
				binding.rtBaseColor.factorComponentCount = block.factorComponentCount;
				std::memcpy(binding.rtBaseColor.constantScale, block.constantScale, sizeof(block.constantScale));
				_nextBlockOffset += kBlockBytes;
				return binding;
			}

			/** 既定マテリアル(GpuMaterial: +0 baseColor float4 / +16 粗さ・金属度 / +24 テクスチャ参照)の結線。所在は RayTracingScene が合成する。 */
			[[nodiscard]] MeshMaterialBinding MakeDefaultMaterialBinding(const float (&baseColor)[4], uint32_t textureRef)
			{
				EXPECT_LE(_nextBlockOffset + kBlockBytes, kMaterialParamsBytes);
				auto* const base{ static_cast<uint8_t*>(_device->GetMappedAddress(_materialParams)) + _nextBlockOffset };
				std::memcpy(base + 0, baseColor, sizeof(baseColor));
				std::memcpy(base + 24, &textureRef, sizeof(uint32_t));
				MeshMaterialBinding binding{};
				binding.paramOffset = _nextBlockOffset;
				binding.rtDefaultMaterialLayout = true;
				_nextBlockOffset += kBlockBytes;
				return binding;
			}

			/** RtAlbedo の画面中心の期待値(DebugView.slang: LinearToSrgb(albedo × 陰影)。四角形の法線 -Z では陰影 = 0.25)。 */
			[[nodiscard]] static std::array<int32_t, 3> ExpectedAlbedo(float r, float g, float b)
			{
				const auto encode{ [](float linear)
				{
					const float x{ (std::min)((std::max)(linear * 0.25f, 0.0f), 1.0f) };
					const float srgb{ x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f };
					return static_cast<int32_t>(srgb * 255.0f + 0.5f);
				} };
				return { encode(r), encode(g), encode(b) };
			}

			/** 画素の各成分が期待値から ±tolerance 以内か。 */
			[[nodiscard]] static bool Near(const std::array<int32_t, 3>& actual, const std::array<int32_t, 3>& expected, int32_t tolerance = 3)
			{
				for (uint32_t i{ 0 }; i < 3; ++i)
				{
					if (std::abs(actual[i] - expected[i]) > tolerance)
					{
						return false;
					}
				}
				return true;
			}

			/** パラメータバッファの offset へ float を書く(GPU は前フレームの完了待ち済み = Render は WaitIdle で終わる)。 */
			void WriteBlockFloat(uint32_t offset, float value)
			{
				ASSERT_LE(offset + sizeof(float), kMaterialParamsBytes);
				std::memcpy(static_cast<uint8_t*>(_device->GetMappedAddress(_materialParams)) + offset, &value, sizeof(float));
			}

			/** テクスチャ .a をマスクにする結線(しきい値 alphaCutoff)。 */
			[[nodiscard]] MeshMaterialBinding MakeBinding(bool masked, rhi::TextureHandle albedo, float alphaCutoff = 0.5f)
			{
				return MakeBinding(masked, MaskBlock{ .textureRef = _device->GetSrvIndex(albedo), .clipValue = alphaCutoff });
			}

			struct Result
			{
				std::array<int32_t, 3> center{}; // 画面中心の RGB
				RayTracingScene::Stats stats{};
			};

			/** meshes を RayTracingScene に載せ、RT 検証ビュー(既定 RtInstance)を描いて画面中心の色を返す。 */
			[[nodiscard]] Result Render(const MeshFeature& meshes, DebugViewMode mode = DebugViewMode::RtInstance)
			{
				RenderMeshSystem meshSystem{ *_device, *_uploads };
				RayTracingScene rayTracing{ *_device, meshSystem };
				return Render(rayTracing, meshes, nullptr, 0, mode);
			}

			/**
			* 1 フレーム: (skinning があれば)スキニングのパス → rayTracing.Update → RT 検証ビュー → 画面中心の色。
			* rayTracing / skinning はフレームをまたいで持ち越せる(BLAS のビルド → refit の検証用)。
			*/
			[[nodiscard]] Result Render(RayTracingScene& rayTracing, const MeshFeature& meshes, SkinningFeature* skinning, uint64_t frameIndex,
				DebugViewMode mode = DebugViewMode::RtInstance)
			{
				// 本番と同じくフレームを進める(scratch の解放・詰め直し前の BLAS の回収は Device::FrameCount で判定する)。
				_device->BeginFrame();
				_uploads->Flush();
				DebugViewPass debugView{ *_device, *_shaders, *_psoCache };

				// カメラ: z = -2 から +Z を見る(四角形は z >= 0.5 の正面)。
				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 0.0f, -2.0f }) };
				RenderView view{};
				view.SetDimensions(kSize, kSize);
				view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, 1.0f, 0.1f));

				RenderGraph graph{ *_device, *_pool };
				if (skinning != nullptr)
				{
					skinning->AddPasses(graph, frameIndex);
				}
				if (_bakeMaterials != nullptr)
				{
					_bakeMaterials->Flush(graph); // 焼いた面のテスト: 焼く CS が読むマテリアルバッファを写す(本番の CollectNode と同じ順)
				}
				rayTracing.Update(graph, meshes, skinning);
				Result result{};
				result.stats = rayTracing.LastStats();
				EXPECT_TRUE(rayTracing.IsReady());

				DebugViewInputs inputs{};
				inputs.tlasSrv = rayTracing.TlasSrv();
				inputs.shadeTableSrv = rayTracing.ShadeTableSrv();
				inputs.shadeTableOffset = rayTracing.ShadeTableOffsetBytes();
				const rhi::BufferDesc materialParamsDesc{ .sizeInBytes = kMaterialParamsBytes,
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload };
				inputs.materials = MaterialBufferRef{
					.handle = graph.ImportBuffer(u8"RtMaterialParams", _materialParams, materialParamsDesc,
						rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel),
					.srvIndex = _device->GetSrvIndex(_materialParams) };
				const RGTextureHandle output{ debugView.AddPass(graph, inputs, kSize, kSize, mode, 1.0f, 0.1f, view) };

				// B8G8R8A8 64x64 = 行 256B ちょうど。
				constexpr uint64_t kImageBytes{ static_cast<uint64_t>(kSize) * 256 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kImageBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RtAlphaTestReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"RtAlphaTestReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kImageBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData { RGTextureSRV source{}; };
				graph.AddComputePass<CopyData>(u8"RtAlphaTestCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.source = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, output](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(output), 0, 0);
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());

				const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				const uint8_t* p{ bytes + static_cast<size_t>(kSize / 2) * 256 + static_cast<size_t>(kSize / 2) * 4 };
				result.center = { p[2], p[1], p[0] };
				_device->DestroyBuffer(readback);
				_device->EndFrame();
				_device->WaitIdle();
				return result;
			}

			/** RT 検証ビューのミス色(DebugView.slang の空色 (0.03, 0.05, 0.10))。 */
			[[nodiscard]] static bool IsMiss(const std::array<int32_t, 3>& c)
			{
				return c[0] <= 10 && c[1] >= 10 && c[1] <= 15 && c[2] >= 23 && c[2] <= 28;
			}

			/** 焼いた面のテスト: Render が rayTracing.Update の前にこのマテリアルバッファを Flush する。 */
			void UseBakeMaterials(MaterialSystem* materials) { _bakeMaterials = materials; }

			/** 焼いた面のテスト材質(Passes/RtSurfaceBakeTest.slang の RtSurfaceBakeTestParams と同じ 16B)。 */
			struct BakeParams final
			{
				float tint[3]{ 1.0f, 1.0f, 1.0f };
				float emissiveScale{ 0.0f };
			};
			/** 焼く CS(entryPoint)を持つ結線。所在の解析は張らない(焼く前の RT は灰 / マスクは不透明)。 */
			[[nodiscard]] MeshMaterialBinding MakeBakedBinding(MaterialSystem& materials, MaterialShaderCache& shaderCache,
				const char* entryPoint, const BakeParams& params, bool masked)
			{
				MeshMaterialBinding binding{};
				binding.masked = masked;
				binding.paramOffset = materials.RegisterBlock(Span<const std::byte>{ reinterpret_cast<const std::byte*>(&params), sizeof(params) });
				binding.rtSurfaceBakePipeline = shaderCache.GetOrCreate(entryPoint,
					_shaders->GetBytecode("Passes.RtSurfaceBakeTest", entryPoint), MaterialVertexPath::SurfaceBake);
				return binding;
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] GpuUploadManager& Uploads() { return *_uploads; }
			[[nodiscard]] ShaderLibrary& Shaders() { return *_shaders; }
			[[nodiscard]] PsoCache& Psos() { return *_psoCache; }

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::vector<std::unique_ptr<StaticMeshRenderResource>> _meshes{};
			std::vector<rhi::TextureHandle> _textures{};
			static constexpr uint32_t kMaterialParamsBytes{ 4096 };
			static constexpr uint32_t kBlockBytes{ 32 };
			rhi::BufferHandle _materialParams{};
			uint32_t _nextBlockOffset{ 0 };
			MaterialSystem* _bakeMaterials{ nullptr };
		};
	}

	// マスクでアルファ 0: 候補が棄却され、レイは抜ける(ミス色)。ForceOpaque を外したインスタンスとして数えられる。
	TEST_F(RayTracingRenderTest, MaskedTransparentTexelIsSkipped)
	{
		const rhi::TextureHandle transparent{ CreateAlphaTexture(0) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeBinding(true, transparent) }, Matrix44f::Identity) };
		const Result result{ Render(meshes) };
		EXPECT_EQ(result.stats.instanceCount, 1u);
		EXPECT_EQ(result.stats.alphaTestedInstanceCount, 1u);
		EXPECT_TRUE(IsMiss(result.center)) << "中心 (" << result.center[0] << "," << result.center[1] << "," << result.center[2] << ")";
		meshes.ReleaseMesh(handle);
	}

	// マスクでアルファ 1: 候補が確定する(ヒット色)。
	TEST_F(RayTracingRenderTest, MaskedOpaqueTexelIsHit)
	{
		const rhi::TextureHandle opaque{ CreateAlphaTexture(255) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeBinding(true, opaque) }, Matrix44f::Identity) };
		const Result result{ Render(meshes) };
		EXPECT_EQ(result.stats.alphaTestedInstanceCount, 1u);
		EXPECT_FALSE(IsMiss(result.center));
		meshes.ReleaseMesh(handle);
	}

	// しきい値はマテリアルごと(cook の opacityMaskClipValue): アルファ 0.6 は、しきい値 0.75 なら抜け、0.5 なら当たる。
	TEST_F(RayTracingRenderTest, MaskedUsesMaterialCutoff)
	{
		const rhi::TextureHandle partial{ CreateAlphaTexture(153) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeBinding(true, partial, 0.75f) }, Matrix44f::Identity) };
		const Result high{ Render(meshes) };
		EXPECT_TRUE(IsMiss(high.center)) << "しきい値 0.75 でアルファ 0.6 が当たっている";

		meshes.SetMesh(handle, quad, { MakeBinding(true, partial, 0.5f) });
		const Result low{ Render(meshes) };
		EXPECT_FALSE(IsMiss(low.center)) << "しきい値 0.5 でアルファ 0.6 が抜けている";
		meshes.ReleaseMesh(handle);
	}

	// マスクでないマテリアルはテクスチャのアルファが 0 でも当たる(ForceOpaque でハードウェアが確定し、アルファを見ない)。
	TEST_F(RayTracingRenderTest, NonMaskedIgnoresAlpha)
	{
		const rhi::TextureHandle transparent{ CreateAlphaTexture(0) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeBinding(false, transparent) }, Matrix44f::Identity) };
		const Result result{ Render(meshes) };
		EXPECT_EQ(result.stats.alphaTestedInstanceCount, 0u);
		EXPECT_FALSE(IsMiss(result.center));
		meshes.ReleaseMesh(handle);
	}

	// 手前のマスク(アルファ 0)を抜けて、奥の不透明な四角形に当たる(候補を棄却した後も探索が続く)。
	TEST_F(RayTracingRenderTest, RayContinuesBehindSkippedCandidate)
	{
		const rhi::TextureHandle transparent{ CreateAlphaTexture(0) };
		const rhi::TextureHandle opaque{ CreateAlphaTexture(255) };
		const StaticMeshRenderResource& front{ CreateQuad(0.5f) };
		const StaticMeshRenderResource& back{ CreateQuad(1.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle frontHandle{ meshes.AcquireMesh(front, { MakeBinding(true, transparent) }, Matrix44f::Identity) };

		const MeshHandle backHandle{ meshes.AcquireMesh(back, { MakeBinding(false, opaque) }, Matrix44f::Identity) };
		const Result both{ Render(meshes) };
		EXPECT_EQ(both.stats.instanceCount, 2u);
		EXPECT_EQ(both.stats.alphaTestedInstanceCount, 1u);
		EXPECT_FALSE(IsMiss(both.center)) << "奥の四角形に届いていない";

		// 比較用: 手前を不透明にすると手前に当たる(RtInstance はエントリ index で色分けするので、奥のヒットと色が違う)。
		meshes.SetMesh(frontHandle, front, { MakeBinding(false, transparent) });
		const Result frontHit{ Render(meshes) };
		EXPECT_EQ(frontHit.stats.alphaTestedInstanceCount, 0u);
		EXPECT_NE(both.center, frontHit.center) << "マスクの手前で止まっている(奥と同じ色にならない)";
		meshes.ReleaseMesh(frontHandle);
		meshes.ReleaseMesh(backHandle);
	}

	// 参照の上位 8bit(動的サンプラ)は RT では捨てて下位 24bit を SRV として読む(混ぜたまま読むと不正 descriptor)。
	TEST_F(RayTracingRenderTest, MaskedTextureRefIgnoresSamplerBits)
	{
		const rhi::TextureHandle transparent{ CreateAlphaTexture(0) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MaskBlock block{ .textureRef = Device().GetSrvIndex(transparent) | (3u << 24) };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeBinding(true, block) }, Matrix44f::Identity) };
		const Result result{ Render(meshes) };
		EXPECT_EQ(result.stats.alphaTestedInstanceCount, 1u);
		EXPECT_TRUE(IsMiss(result.center)) << "上位 8bit 付きの参照でアルファ 0 が当たっている";
		meshes.ReleaseMesh(handle);
	}

	// 動的係数と定数倍率もマスクに掛かる: 不透明テクセル × 係数 0.25 は 0.5 未満で抜け、係数 1 × 定数 0.75 は当たる。
	TEST_F(RayTracingRenderTest, MaskedFactorAndConstantScaleOpacity)
	{
		const rhi::TextureHandle opaque{ CreateAlphaTexture(255) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const uint32_t srv{ Device().GetSrvIndex(opaque) };
		const MeshHandle handle{ meshes.AcquireMesh(quad,
			{ MakeBinding(true, MaskBlock{ .textureRef = srv, .hasFactor = true, .factor = 0.25f }) }, Matrix44f::Identity) };
		const Result scaledDown{ Render(meshes) };
		EXPECT_TRUE(IsMiss(scaledDown.center)) << "係数 0.25 が掛かっていない";

		meshes.SetMesh(handle, quad, { MakeBinding(true, MaskBlock{ .textureRef = srv, .hasFactor = true, .factor = 1.0f, .constantScale = 0.75f }) });
		const Result kept{ Render(meshes) };
		EXPECT_FALSE(IsMiss(kept.center)) << "1 × 0.75 >= 0.5 が抜けている";

		meshes.SetMesh(handle, quad, { MakeBinding(true, MaskBlock{ .textureRef = srv, .constantScale = 0.25f }) });
		const Result constantOnly{ Render(meshes) };
		EXPECT_TRUE(IsMiss(constantOnly.center)) << "定数 0.25 が掛かっていない";
		meshes.ReleaseMesh(handle);
	}

	// RT はブロックを毎回読む(値をコピーしない): 結線を変えずにブロックのしきい値・係数を書き換えると次のフレームから効く
	// (インスタンスの override / Dynamic Material Instance の値の変更がそのまま RT に届く)。
	TEST_F(RayTracingRenderTest, MaskedReadsParameterBlockEachFrame)
	{
		const rhi::TextureHandle partial{ CreateAlphaTexture(153) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshMaterialBinding binding{ MakeBinding(true, MaskBlock{ .textureRef = Device().GetSrvIndex(partial), .clipValue = 0.5f,
			.hasFactor = true, .factor = 1.0f }) };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		const Result before{ Render(meshes) };
		EXPECT_FALSE(IsMiss(before.center)) << "アルファ 0.6 >= しきい値 0.5 が抜けている";

		WriteBlockFloat(binding.paramOffset + 4, 0.75f); // しきい値だけ上げる
		const Result raisedClip{ Render(meshes) };
		EXPECT_TRUE(IsMiss(raisedClip.center)) << "ブロックのしきい値の変更が効いていない";

		WriteBlockFloat(binding.paramOffset + 4, 0.5f);
		WriteBlockFloat(binding.paramOffset + 8, 0.5f); // 係数を下げる: 0.6 × 0.5 < 0.5
		const Result loweredFactor{ Render(meshes) };
		EXPECT_TRUE(IsMiss(loweredFactor.center)) << "ブロックの係数の変更が効いていない";
		meshes.ReleaseMesh(handle);
	}

	// テクスチャ欄が 0xFFFFFFFF(テクスチャ未設定)ならテクスチャ項は 1 = 係数だけで決まる(無効値を SRV へ落として読まない)。
	TEST_F(RayTracingRenderTest, MaskedInvalidTextureRefUsesFactorOnly)
	{
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad,
			{ MakeBinding(true, MaskBlock{ .hasFactor = true, .factor = 0.2f }) }, Matrix44f::Identity) };
		const Result low{ Render(meshes) };
		EXPECT_TRUE(IsMiss(low.center)) << "テクスチャ無し × 係数 0.2 が当たっている";

		meshes.SetMesh(handle, quad, { MakeBinding(true, MaskBlock{ .hasFactor = true, .factor = 0.9f }) });
		const Result high{ Render(meshes) };
		EXPECT_FALSE(IsMiss(high.center)) << "テクスチャ無し × 係数 0.9 が抜けている";
		meshes.ReleaseMesh(handle);
	}

	// マスクの所在が分からない Masked(cook が形を受けなかった)は RT では不透明: ForceOpaque のまま当たる。
	TEST_F(RayTracingRenderTest, MaskedWithoutSourceIsOpaque)
	{
		const rhi::TextureHandle transparent{ CreateAlphaTexture(0) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		MeshMaterialBinding binding{ MakeBinding(true, transparent) };
		binding.rtOpacity = MaterialRtSourceBinding{};
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		const Result result{ Render(meshes) };
		EXPECT_EQ(result.stats.alphaTestedInstanceCount, 0u);
		EXPECT_FALSE(IsMiss(result.center));
		meshes.ReleaseMesh(handle);
	}

	// ベースカラーの所在(RtAlbedo): テクスチャ.rgb × rgb 係数 × 定数。どれか 1 つを落とすと画素が変わる。
	TEST_F(RayTracingRenderTest, AlbedoIsTextureTimesFactorTimesConstant)
	{
		const uint8_t texels[16]{ 204, 204, 204, 255, 204, 204, 204, 255, 204, 204, 204, 255, 204, 204, 204, 255 };
		const rhi::TextureHandle texture{ CreateTexture(texels) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeColorBinding(ColorBlock{ .textureRef = Device().GetSrvIndex(texture),
			.factorComponentCount = 3, .factor = { 1.0f, 0.5f, 0.25f }, .constantScale = { 1.0f, 1.0f, 2.0f } }) }, Matrix44f::Identity) };
		const Result result{ Render(meshes, DebugViewMode::RtAlbedo) };
		const float t{ 204.0f / 255.0f };
		const std::array<int32_t, 3> expected{ ExpectedAlbedo(t * 1.0f, t * 0.5f, t * 0.25f * 2.0f) };
		EXPECT_TRUE(Near(result.center, expected)) << "中心 (" << result.center[0] << "," << result.center[1] << "," << result.center[2]
			<< ") 期待 (" << expected[0] << "," << expected[1] << "," << expected[2] << ")";

		// スカラ係数は rgb へブロードキャスト。テクスチャ欄 = 無効値ならテクスチャ項は 1。
		meshes.SetMesh(handle, quad, { MakeColorBinding(ColorBlock{ .factorComponentCount = 1, .factor = { 0.5f, 0.0f, 0.0f } }) });
		const Result scalar{ Render(meshes, DebugViewMode::RtAlbedo) };
		const std::array<int32_t, 3> expectedScalar{ ExpectedAlbedo(0.5f, 0.5f, 0.5f) };
		EXPECT_TRUE(Near(scalar.center, expectedScalar)) << "中心 (" << scalar.center[0] << "," << scalar.center[1] << "," << scalar.center[2] << ")";
		meshes.ReleaseMesh(handle);
	}

	// 所在の無いベースカラーは灰(0.5)。旧実装の「先頭テクスチャ」を黙って使わない。
	TEST_F(RayTracingRenderTest, AlbedoWithoutSourceIsGray)
	{
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		MeshMaterialBinding binding{ MakeColorBinding(ColorBlock{ .factorComponentCount = 3, .factor = { 1.0f, 0.0f, 0.0f } }) };
		binding.rtBaseColor = MaterialRtSourceBinding{};
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		const Result result{ Render(meshes, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(result.center, ExpectedAlbedo(0.5f, 0.5f, 0.5f))) << "中心 (" << result.center[0] << "," << result.center[1] << "," << result.center[2] << ")";
		meshes.ReleaseMesh(handle);
	}

	// 既定マテリアル(GpuMaterial)は RayTracingScene が所在を合成する: baseColor.rgb(+0)× テクスチャ(+24)。
	TEST_F(RayTracingRenderTest, AlbedoOfDefaultMaterialLayout)
	{
		// テクスチャは白でない色(テクスチャ項を落とすと baseColor だけになり画素が変わる)。
		const uint8_t texels[16]{ 255, 128, 0, 255, 255, 128, 0, 255, 255, 128, 0, 255, 255, 128, 0, 255 };
		const rhi::TextureHandle orange{ CreateTexture(texels) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const float baseColor[4]{ 0.2f, 0.6f, 1.0f, 1.0f };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeDefaultMaterialBinding(baseColor, Device().GetSrvIndex(orange)) }, Matrix44f::Identity) };
		const Result result{ Render(meshes, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(result.center, ExpectedAlbedo(0.2f, 0.6f * 128.0f / 255.0f, 0.0f))) << "中心 (" << result.center[0] << "," << result.center[1] << "," << result.center[2] << ")";

		// テクスチャ無し(参照 = 無効値)は baseColor だけ。
		meshes.SetMesh(handle, quad, { MakeDefaultMaterialBinding(baseColor, 0xFFFFFFFFu) });
		const Result untextured{ Render(meshes, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(untextured.center, ExpectedAlbedo(0.2f, 0.6f, 1.0f))) << "中心 (" << untextured.center[0] << "," << untextured.center[1] << "," << untextured.center[2] << ")";
		meshes.ReleaseMesh(handle);
	}

	// UV1 の所在は UV1 で読む: 左上のテクセルだけ赤のテクスチャを、UV1 = (0.25, 0.25)(左上のテクセル中心)なら赤 1、
	// UV0(画面中心 = テクスチャ中心 = 4 テクセルの平均)なら赤 0.25 で読む。
	TEST_F(RayTracingRenderTest, AlbedoReadsSelectedUvSet)
	{
		const uint8_t texels[16]{ 255, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255 };
		const rhi::TextureHandle corner{ CreateTexture(texels) };
		const float uv1[2]{ 0.25f, 0.25f };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f, uv1) };
		MeshFeature meshes{ Device() };
		const uint32_t srv{ Device().GetSrvIndex(corner) };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MakeColorBinding(ColorBlock{ .textureRef = srv, .uvSet = 1 }) }, Matrix44f::Identity) };
		const Result byUv1{ Render(meshes, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(byUv1.center, ExpectedAlbedo(1.0f, 0.0f, 0.0f))) << "UV1: 中心 (" << byUv1.center[0] << "," << byUv1.center[1] << "," << byUv1.center[2] << ")";

		meshes.SetMesh(handle, quad, { MakeColorBinding(ColorBlock{ .textureRef = srv, .uvSet = 0 }) });
		const Result byUv0{ Render(meshes, DebugViewMode::RtAlbedo) };
		// 画素中心は四角形の中心から半画素ずれる = 双線形の重みが 0.25 から少し動くので許容を広げる(UV1 の 1.0 とは十分離れている)。
		EXPECT_TRUE(Near(byUv0.center, ExpectedAlbedo(0.25f, 0.0f, 0.0f), 8)) << "UV0: 中心 (" << byUv0.center[0] << "," << byUv0.center[1] << "," << byUv0.center[2] << ")";
		meshes.ReleaseMesh(handle);
	}

	// 焼いた面(RtSurfaceBake.md §3.6): 焼く前は所在の解析(無ければ灰)、焼いた後はマテリアルの式を UV 空間で評価した値。
	// テスト材質はベースカラー = tint × (u, v, 1)。画面中心 = UV (0.5, 0.5) → (0.5, 0.25, 0.25)(灰 0.5 と緑・青で区別できる)。
	TEST_F(RayTracingRenderTest, BakedSurfaceReplacesAnalyzedAlbedo)
	{
		MaterialSystem materials{ Device() };
		MaterialShaderCache shaderCache{ Device(), Shaders() };
		RtSurfaceBakeCache bake{ Device(), Shaders(), materials };
		UseBakeMaterials(&materials);
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad,
			{ MakeBakedBinding(materials, shaderCache, "CsRtSurfaceBakeTest", BakeParams{ .tint = { 1.0f, 0.5f, 0.25f } }, false) },
			Matrix44f::Identity) };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		RayTracingScene rayTracing{ Device(), meshSystem };
		rayTracing.SetSurfaceBake(&bake);

		const Result beforeBake{ Render(rayTracing, meshes, nullptr, 1, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(beforeBake.center, ExpectedAlbedo(0.5f, 0.5f, 0.5f)))
			<< "焼く前: 中心 (" << beforeBake.center[0] << "," << beforeBake.center[1] << "," << beforeBake.center[2] << ")";
		const Result baked{ Render(rayTracing, meshes, nullptr, 2, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(baked.center, ExpectedAlbedo(0.5f, 0.25f, 0.25f), 6))
			<< "焼いた後: 中心 (" << baked.center[0] << "," << baked.center[1] << "," << baked.center[2] << ")";
		meshes.ReleaseMesh(handle);
		UseBakeMaterials(nullptr);
	}

	// 焼いた面のマスク: 所在の解析が無い Masked でも、焼いた A.a(alphaTestPasses の 0/1)でレイが抜ける / 残る。
	// 焼く前は不透明(従来どおり)。ブロックを書き換えると焼き直して判定が変わる。
	TEST_F(RayTracingRenderTest, BakedSurfaceMaskWithoutAnalyzedSource)
	{
		MaterialSystem materials{ Device() };
		MaterialShaderCache shaderCache{ Device(), Shaders() };
		RtSurfaceBakeCache bake{ Device(), Shaders(), materials };
		UseBakeMaterials(&materials);
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshMaterialBinding binding{ MakeBakedBinding(materials, shaderCache, "CsRtSurfaceBakeMaskTest",
			BakeParams{ .emissiveScale = 0.0f }, true) };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		RayTracingScene rayTracing{ Device(), meshSystem };
		rayTracing.SetSurfaceBake(&bake);

		const Result beforeBake{ Render(rayTracing, meshes, nullptr, 1) };
		EXPECT_EQ(beforeBake.stats.alphaTestedInstanceCount, 0u);
		EXPECT_FALSE(IsMiss(beforeBake.center)) << "焼く前は不透明";
		const Result cutOut{ Render(rayTracing, meshes, nullptr, 2) };
		EXPECT_EQ(cutOut.stats.alphaTestedInstanceCount, 1u);
		EXPECT_TRUE(IsMiss(cutOut.center)) << "焼いた A.a = 0 で抜ける";

		const BakeParams kept{ .emissiveScale = 2.0f };
		ASSERT_TRUE(materials.UpdateBlock(binding.paramOffset, Span<const std::byte>{ reinterpret_cast<const std::byte*>(&kept), sizeof(kept) }));
		(void)Render(rayTracing, meshes, nullptr, 3); // 書き換えを写して焼き直す
		const Result keptResult{ Render(rayTracing, meshes, nullptr, 4) };
		EXPECT_FALSE(IsMiss(keptResult.center)) << "焼き直した A.a = 1 で残る";
		meshes.ReleaseMesh(handle);
		UseBakeMaterials(nullptr);
	}

	// 頂点カラーを掛けるマスク(glTF の取り込み = テクスチャ.a × 頂点カラー.a。MeshletCookQuality.md §60): テクスチャ.a = 1 でも、
	// 頂点カラーの a = 0 ならレイは抜ける。所在に頂点カラーの印が無ければ(修正前の形)当たる = 印を落とすと落ちる。
	TEST_F(RayTracingRenderTest, MaskedMultipliesVertexColorAlpha)
	{
		const rhi::TextureHandle opaque{ CreateAlphaTexture(255) };
		const uint8_t clearAlpha[4]{ 255, 255, 255, 0 };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f, nullptr, clearAlpha) };
		MeshFeature meshes{ Device() };
		MeshMaterialBinding binding{ MakeBinding(true, opaque) };
		binding.rtOpacity.vertexColor = true;
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		const Result withVertexColor{ Render(meshes) };
		EXPECT_EQ(withVertexColor.stats.alphaTestedInstanceCount, 1u);
		EXPECT_TRUE(IsMiss(withVertexColor.center)) << "頂点カラーの a = 0 で当たっている";

		binding.rtOpacity.vertexColor = false;
		meshes.SetMesh(handle, quad, { binding });
		const Result withoutVertexColor{ Render(meshes) };
		EXPECT_FALSE(IsMiss(withoutVertexColor.center)) << "頂点カラーを掛けない所在でテクスチャ.a = 1 が抜けている";
		meshes.ReleaseMesh(handle);
	}

	// 頂点カラーを持たないメッシュは頂点カラー = 1(印があっても当たる)。
	TEST_F(RayTracingRenderTest, MaskedVertexColorDefaultsToWhite)
	{
		const rhi::TextureHandle opaque{ CreateAlphaTexture(255) };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		MeshMaterialBinding binding{ MakeBinding(true, opaque) };
		binding.rtOpacity.vertexColor = true;
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		const Result result{ Render(meshes) };
		EXPECT_FALSE(IsMiss(result.center)) << "頂点カラーの無いメッシュが抜けている";
		meshes.ReleaseMesh(handle);
	}

	// ベースカラーの所在に頂点カラーの rgb を掛ける(RtAlbedo)。印が無ければテクスチャの色のまま。
	TEST_F(RayTracingRenderTest, AlbedoMultipliesVertexColor)
	{
		const uint8_t white[16]{ 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 };
		const rhi::TextureHandle texture{ CreateTexture(white) };
		const uint8_t tint[4]{ 255, 128, 64, 255 };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f, nullptr, tint) };
		MeshFeature meshes{ Device() };
		MeshMaterialBinding binding{ MakeColorBinding(ColorBlock{ .textureRef = Device().GetSrvIndex(texture) }) };
		binding.rtBaseColor.vertexColor = true;
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		const Result tinted{ Render(meshes, DebugViewMode::RtAlbedo) };
		const std::array<int32_t, 3> expected{ ExpectedAlbedo(1.0f, 128.0f / 255.0f, 64.0f / 255.0f) };
		EXPECT_TRUE(Near(tinted.center, expected)) << "中心 (" << tinted.center[0] << "," << tinted.center[1] << "," << tinted.center[2]
			<< ") 期待 (" << expected[0] << "," << expected[1] << "," << expected[2] << ")";

		binding.rtBaseColor.vertexColor = false;
		meshes.SetMesh(handle, quad, { binding });
		const Result plain{ Render(meshes, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(plain.center, ExpectedAlbedo(1.0f, 1.0f, 1.0f))) << "中心 (" << plain.center[0] << "," << plain.center[1] << "," << plain.center[2] << ")";
		meshes.ReleaseMesh(handle);
	}

	// 焼いた面は頂点カラー = 1 で焼く(RtSurfaceBake.md §3.5)。マスクが頂点カラーを掛けるときは、焼いた A.a(= 1)ではなく所在の式で
	// 判定する(頂点カラーの a = 0 で抜ける)。印が無ければ焼いた A.a で当たる(従来どおり)。
	TEST_F(RayTracingRenderTest, BakedMaskStillAppliesVertexColorAlpha)
	{
		MaterialSystem materials{ Device() };
		MaterialShaderCache shaderCache{ Device(), Shaders() };
		RtSurfaceBakeCache bake{ Device(), Shaders(), materials };
		UseBakeMaterials(&materials);
		const uint8_t clearAlpha[4]{ 255, 255, 255, 0 };
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f, nullptr, clearAlpha) };
		MeshFeature meshes{ Device() };
		// emissiveScale 2 = 焼いた A.a = 1(残る)。所在: マスク = 頂点カラーの a(テクスチャ・係数なし)、しきい値 = tint[1](+4)= 0.5。
		MeshMaterialBinding binding{ MakeBakedBinding(materials, shaderCache, "CsRtSurfaceBakeMaskTest",
			BakeParams{ .tint = { 1.0f, 0.5f, 1.0f }, .emissiveScale = 2.0f }, true) };
		binding.rtOpacity.valid = true;
		binding.rtOpacity.vertexColor = true;
		binding.rtClipValue.valid = true;
		binding.rtClipValue.factorOffset = 4;
		binding.rtClipValue.factorComponentCount = 1;
		// RT の検証ビューは所在をテストのパラメータバッファから読む(焼く CS は MaterialSystem のブロックを読む)= 同じ位置へしきい値を書く。
		WriteBlockFloat(binding.paramOffset + 4, 0.5f);
		const MeshHandle handle{ meshes.AcquireMesh(quad, { binding }, Matrix44f::Identity) };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		RayTracingScene rayTracing{ Device(), meshSystem };
		rayTracing.SetSurfaceBake(&bake);

		(void)Render(rayTracing, meshes, nullptr, 1); // 焼く
		const Result baked{ Render(rayTracing, meshes, nullptr, 2) };
		EXPECT_EQ(baked.stats.alphaTestedInstanceCount, 1u);
		EXPECT_TRUE(IsMiss(baked.center)) << "焼いた A.a = 1 で当たっている(頂点カラーの a = 0 を見ていない)";

		binding.rtOpacity.vertexColor = false;
		meshes.SetMesh(handle, quad, { binding });
		(void)Render(rayTracing, meshes, nullptr, 3);
		const Result bakedOnly{ Render(rayTracing, meshes, nullptr, 4) };
		EXPECT_FALSE(IsMiss(bakedOnly.center)) << "印の無い所在で焼いた A.a = 1 が抜けている";
		meshes.ReleaseMesh(handle);
		UseBakeMaterials(nullptr);
	}

	// 半透明はレイが素通りする(ラスタでも影を落とさず G-Buffer に載らないのと揃える。窓のガラスが GI の光を遮らない)。
	// 後ろの不透明な四角形には当たる。半透明を含むインスタンスは ForceOpaque を外す。
	TEST_F(RayTracingRenderTest, TranslucentIsTransparentToRays)
	{
		const StaticMeshRenderResource& front{ CreateQuad(0.5f) };
		const StaticMeshRenderResource& back{ CreateQuad(1.0f) };
		MeshFeature meshes{ Device() };
		MeshMaterialBinding glass{ MakeColorBinding(ColorBlock{ .factorComponentCount = 3, .factor = { 0.0f, 0.0f, 1.0f } }) };
		glass.translucent = true;
		const MeshHandle frontHandle{ meshes.AcquireMesh(front, { glass }, Matrix44f::Identity) };
		const Result glassOnly{ Render(meshes) };
		EXPECT_EQ(glassOnly.stats.alphaTestedInstanceCount, 1u);
		EXPECT_TRUE(IsMiss(glassOnly.center)) << "半透明だけ = ミス";

		const MeshHandle backHandle{ meshes.AcquireMesh(back,
			{ MakeColorBinding(ColorBlock{ .factorComponentCount = 3, .factor = { 1.0f, 0.0f, 0.0f } }) }, Matrix44f::Identity) };
		const Result behind{ Render(meshes, DebugViewMode::RtAlbedo) };
		EXPECT_TRUE(Near(behind.center, ExpectedAlbedo(1.0f, 0.0f, 0.0f)))
			<< "後ろの赤に当たる: 中心 (" << behind.center[0] << "," << behind.center[1] << "," << behind.center[2] << ")";
		meshes.ReleaseMesh(frontHandle);
		meshes.ReleaseMesh(backHandle);
	}

	// スキンメッシュ: パレット(関節 0 の平行移動)で四角形を動かすと、レイの当たる位置が毎フレーム追従する
	// (初回はビルド、以後は refit。動かしても BLAS は作り直さない)。
	TEST_F(RayTracingRenderTest, SkinnedMeshBlasFollowsPose)
	{
		// 1 関節の四角形(z = 0.5、法線 -Z)。量子化窓は動かす範囲(x ±10)を包む。
		SkinnedRenderMeshData data{};
		data.base = MakeQuadMesh(0.5f);
		for (size_t i = 0; i < data.base.vertices.size(); ++i)
		{
			SkinWeight weight{};
			weight.joints[0] = 0;
			weight.weights[0] = 65535;
			data.weights.push_back(weight);
		}
		data.skeletonGuid = Guid::Generate();
		data.skinJointPathHashes = { HashJointPath(u8"root") };
		data.inverseBind.assign(12, 0.0f);
		data.inverseBind[0] = data.inverseBind[5] = data.inverseBind[10] = 1.0f;
		data.jointBounds = { 1.0f };
		data.quantBoundsMin = Vector3f{ -10.0f, -2.0f, -2.0f };
		data.quantBoundsMax = Vector3f{ 10.0f, 2.0f, 2.0f };
		SkinnedMeshRenderResource resource{ SkinnedMeshRenderResource::Create(Device(), Uploads(), data, u8"RtSkinnedQuad") };
		ASSERT_TRUE(resource.IsValid());

		SkinningFeature skinning{ Device(), Uploads(), Shaders(), Psos() };
		const SkinningHandle skin{ skinning.Acquire(&resource) };
		MeshFeature meshes{ Device() };
		const MeshHandle mesh{ meshes.AcquireMesh(resource.LodBase(0), { MeshMaterialBinding{} }, Matrix44f::Identity) };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		RayTracingScene rayTracing{ Device(), meshSystem };

		const auto frame = [&](uint64_t frameIndex, float offsetX)
		{
			SkinningPaletteRecord palette{};
			palette.rows[0] = palette.rows[5] = palette.rows[10] = 1.0f;
			palette.rows[3] = offsetX;
			skinning.SetPalette(skin, Span<const SkinningPaletteRecord>{ &palette, 1 });
			skinning.BeginFrame(frameIndex);
			const SkinningFeature::FrameState state{ skinning.GetFrameState(skin) };
			meshes.SetSkinnedFrameState(mesh, state.curSrv, state.prevSrv, Vector3f{ offsetX, 0.0f, 0.5f }, 1.0f, skin);
			return Render(rayTracing, meshes, &skinning, frameIndex);
		};

		const Result bind{ frame(1, 0.0f) };
		EXPECT_EQ(bind.stats.instanceCount, 1u);
		EXPECT_EQ(bind.stats.blasBuildCount, 1u);
		EXPECT_EQ(bind.stats.blasUpdateCount, 0u);
		EXPECT_FALSE(IsMiss(bind.center)) << "バインドポーズの四角形が画面中心に無い";

		const Result moved{ frame(2, 5.0f) };
		EXPECT_EQ(moved.stats.blasBuildCount, 0u);
		EXPECT_EQ(moved.stats.blasUpdateCount, 1u);
		EXPECT_TRUE(IsMiss(moved.center)) << "動かした四角形がまだ画面中心にある(refit が効いていない)";

		const Result back{ frame(3, 0.0f) };
		EXPECT_EQ(back.stats.blasUpdateCount, 1u);
		EXPECT_FALSE(IsMiss(back.center)) << "戻した四角形が画面中心に無い";

		meshes.ReleaseMesh(mesh);
		skinning.Release(skin);
		Device().WaitIdle();
		resource.Destroy(Device());
	}

	// 静的メッシュの BLAS は、ビルドを GPU が終えた後のフレームで必要量へ詰め直され(以後は詰め直さない)、
	// 詰め直した BLAS でも同じように当たる。詰め直す前の BLAS はその次のフレームで破棄される。
	TEST_F(RayTracingRenderTest, StaticBlasIsCompactedAfterBuild)
	{
		const StaticMeshRenderResource& quad{ CreateQuad(0.5f) };
		MeshFeature meshes{ Device() };
		const MeshHandle handle{ meshes.AcquireMesh(quad, { MeshMaterialBinding{} }, Matrix44f::Identity) };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		RayTracingScene rayTracing{ Device(), meshSystem };

		const Result built{ Render(rayTracing, meshes, nullptr, 1) };
		EXPECT_EQ(built.stats.blasBuildCount, 1u);
		EXPECT_EQ(built.stats.blasCompactCount, 0u);
		EXPECT_FALSE(IsMiss(built.center));
		const rhi::AccelStructHandle source{ meshSystem.AccessBlas(quad).handle };
		const uint64_t sourceBytes{ Device().GetAccelStructSizeBytes(source) };

		// Render は GPU の完了を待つので、次のフレームで圧縮後サイズが分かって詰め直される。
		const Result compacted{ Render(rayTracing, meshes, nullptr, 2) };
		EXPECT_EQ(compacted.stats.blasBuildCount, 0u);
		EXPECT_EQ(compacted.stats.blasCompactCount, 1u);
		EXPECT_FALSE(IsMiss(compacted.center)) << "詰め直した BLAS に当たらない";
		const RenderMeshSystem::BlasEntry& entry{ meshSystem.AccessBlas(quad) };
		EXPECT_TRUE(entry.compacted);
		EXPECT_FALSE(entry.handle == source);
		EXPECT_LE(Device().GetAccelStructSizeBytes(entry.handle), sourceBytes);

		// 以後は詰め直さず、元の BLAS は回収される。
		const Result steady{ Render(rayTracing, meshes, nullptr, 3) };
		EXPECT_EQ(steady.stats.blasCompactCount, 0u);
		EXPECT_EQ(steady.stats.blasBuildCount, 0u);
		EXPECT_FALSE(IsMiss(steady.center));
		EXPECT_FALSE(meshSystem.AccessBlas(quad).retiringSource.IsValid()) << "詰め直す前の BLAS が回収されていない";
		meshes.ReleaseMesh(handle);
	}
}
