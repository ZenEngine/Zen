#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/TerrainSurfaceComposeRef.h>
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
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 地形 地表合成(TerrainSurfaceComposite.md §3)の GPU 合成 == CPU 参照実装(TerrainSurfaceComposeRef.h)。
// 合成テクスチャ 3 面を読み戻し、全テクセルを ±1 LSB で突き合わせる。隣ノードのガターが隣の内側と一致することも固定する。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kN{ kTerrainRenderSamplesPerNode };
		constexpr uint32_t kQ{ kTerrainRenderQuadsPerNode };

		/** 2×2 セクタ・2 段(ルート lod1 + 子 4)。高さは平坦、MaterialID は LOD0 グローバル座標の関数(隣で連続)。 */
		struct SurfaceTestData final
		{
			std::vector<uint16_t> heights{};
			std::vector<uint8_t> ids[5]{};
			std::vector<TerrainNodeDesc> nodes{};
			std::vector<TerrainLayerDesc> layers{};
			TerrainRenderView view{};

			static uint32_t GlobalId(const uint32_t gx, const uint32_t gz) // 0..3(層 3 = 未定義 = エラー色)
			{
				return (gx / 48u + gz / 40u + ((gx * 7u + gz * 3u) % 11u == 0u ? 1u : 0u)) % 4u;
			}

			void Build()
			{
				heights.assign(static_cast<size_t>(kN) * kN, 32768);
				const auto fill{ [&](std::vector<uint8_t>& dst, uint32_t baseCol, uint32_t baseRow, uint32_t stride) {
					dst.resize(static_cast<size_t>(kN) * kN);
					for (uint32_t j = 0; j < kN; ++j)
						for (uint32_t i = 0; i < kN; ++i)
							dst[j * kN + i] = static_cast<uint8_t>(GlobalId(baseCol + i * stride, baseRow + j * stride));
				} };
				nodes.clear();
				TerrainNodeDesc root{};
				root.lod = 1; root.gridX = 0; root.gridZ = 0; root.childBase = 1;
				root.minHeight = 50.0f; root.maxHeight = 50.0f;
				root.heights = Span<const uint16_t>{ heights.data(), heights.size() };
				fill(ids[0], 0, 0, 2);
				root.materialIds = Span<const uint8_t>{ ids[0].data(), ids[0].size() };
				nodes.push_back(root);
				for (uint32_t k = 0; k < 4; ++k)
				{
					TerrainNodeDesc child{};
					child.lod = 0; child.gridX = static_cast<int32_t>(k & 1); child.gridZ = static_cast<int32_t>(k >> 1);
					child.minHeight = 50.0f; child.maxHeight = 50.0f;
					child.heights = Span<const uint16_t>{ heights.data(), heights.size() };
					fill(ids[1 + k], (k & 1) * kQ, (k >> 1) * kQ, 1);
					child.materialIds = Span<const uint8_t>{ ids[1 + k].data(), ids[1 + k].size() };
					nodes.push_back(child);
				}
				layers.clear();
				for (uint32_t l = 0; l < 3; ++l)
				{
					TerrainLayerDesc layer{}; // テクスチャ無し = パレット色
					layer.tilingMeters = 4.0f + static_cast<float>(l);
					layer.heightBlendSharpness = 0.2f + 0.15f * static_cast<float>(l);
					layers.push_back(layer);
				}
				view = TerrainRenderView{};
				view.sampleSpacing = 0.5f;
				view.heightOffset = 0.0f;
				view.heightScale = 100.0f;
				view.sectorsX = 2; view.sectorsZ = 2;
				view.lodCount = 2; view.rootCount = 1;
				view.nodes = Span<const TerrainNodeDesc>{ nodes.data(), nodes.size() };
				view.layers = Span<const TerrainLayerDesc>{ layers.data(), layers.size() };
			}

			/** 参照実装用の層テーブル(GPU の TerrainLayerGpu と同じ定数)。 */
			[[nodiscard]] std::vector<TerrainSurfaceRefLayer> RefLayers() const
			{
				std::vector<TerrainSurfaceRefLayer> ref{};
				for (const TerrainLayerDesc& layer : layers)
				{
					TerrainSurfaceRefLayer r{};
					r.heightBlendSharpness = layer.heightBlendSharpness;
					ref.push_back(r);
				}
				return ref;
			}
		};

		class TerrainSurfaceComposeTest : public ::testing::Test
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
				_terrain = std::make_unique<TerrainFeature>(*_device, *_uploads, *_shaders, *_psoCache, *_materialShaders, *_meshFeature);
			}

			void TearDown() override
			{
				if (!_device) return;
				_device->WaitIdle();
				_terrain.reset();
				if (_resource) { _resource->Destroy(*_device); _resource.reset(); }
				_meshFeature.reset();
				_materialShaders.reset();
				_materials.reset();
				_uploads.reset();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) continue;
					ADD_FAILURE() << text;
				}
			}

			void RunFrame(const Vector3f& camera)
			{
				const uint64_t frame{ ++_frame };
				_terrain->UpdateLod(camera, frame);
				_uploads->Flush();
				RenderGraph graph{ *_device, *_pool };
				_materials->Flush(graph);
				_terrain->AddPasses(graph, frame);
				_uploads->Flush();
				graph.Compile();
				graph.Execute();
				_device->WaitIdle();
			}

			/** 合成テクスチャ(現在状態 SrvPixel)を読み戻す(行ピッチを畳んだ密配列)。 */
			std::vector<uint8_t> ReadbackTexture(const rhi::TextureHandle texture, uint32_t& outBytesPerPixel)
			{
				const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				outBytesPerPixel = static_cast<uint32_t>(layout.rowSizeInBytes / desc.width);
				rhi::BufferDesc readbackDesc{};
				readbackDesc.sizeInBytes = layout.totalBytes;
				readbackDesc.usage = rhi::BufferUsage::CopyDst;
				readbackDesc.memory = rhi::MemoryAccess::Readback;
				readbackDesc.debugName = u8"TerrainSurfaceReadback";
				const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };
				{
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle src{ graph.ImportTexture(u8"TerrainSurfaceReadSrc", texture, desc,
						rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
					const RGBufferHandle dst{ graph.ImportBuffer(u8"TerrainSurfaceReadDst", readback, readbackDesc,
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData final { RGTextureSRV src{}; };
					(void)graph.AddComputePass<CopyData>(u8"TerrainSurfaceReadback",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.src = builder.Read(graph.CreateSRV(src), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(dst, rhi::PipelineAccess::CopyDst);
						},
						[readback, src](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(src), 0, 0);
						});
					graph.Compile();
					graph.Execute();
					_device->WaitIdle();
				}
				std::vector<uint8_t> pixels(static_cast<size_t>(desc.width) * desc.height * outBytesPerPixel);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < desc.height; ++y)
				{
					std::memcpy(pixels.data() + static_cast<size_t>(y) * desc.width * outBytesPerPixel,
						mapped + static_cast<size_t>(y) * layout.rowPitchInBytes, static_cast<size_t>(desc.width) * outBytesPerPixel);
				}
				_device->DestroyBuffer(readback);
				return pixels;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<MaterialSystem> _materials{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::unique_ptr<MeshFeature> _meshFeature{};
			std::unique_ptr<TerrainFeature> _terrain{};
			std::unique_ptr<TerrainRenderResource> _resource{};
			SurfaceTestData _data{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(TerrainSurfaceComposeTest, GpuComposeMatchesCpuReferenceAndGuttersMatchNeighbours)
	{
		_data.Build();
		_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, _data.view);
		ASSERT_NE(_resource, nullptr);
		_uploads->Flush();
		const TerrainHandle handle{ _terrain->Acquire(*_resource, Matrix44f::Identity, 1, 2.0f) };
		RunFrame(Vector3f{ 128.0f, 60.0f, 128.0f }); // scale 2 → 4 × LOD0
		const TerrainInstance* instance{ _terrain->GetInstance(handle) };
		ASSERT_NE(instance, nullptr);
		ASSERT_EQ(instance->active.size(), 4u);

		const std::vector<TerrainSurfaceRefLayer> refLayers{ _data.RefLayers() };
		const Span<const TerrainSurfaceRefLayer> layerSpan{ refLayers.data(), refLayers.size() };
		constexpr uint32_t kSize{ kTerrainSurfaceSize };

		struct NodeImages final { int32_t gx, gz; std::vector<uint8_t> albedo, normal, params; };
		std::vector<NodeImages> images{};
		size_t checked{ 0 };
		int maxDiff{ 0 };
		for (const TerrainActiveNode& active : instance->active)
		{
			const TerrainNodeRenderResource& node{ _resource->Nodes()[active.nodeIndex] };
			ASSERT_EQ(node.lod, 0u);
			ASSERT_TRUE(active.surfaceAlbedo.IsValid());
			ASSERT_TRUE(active.surfaceInitialized);
			ASSERT_FALSE(active.surfaceDirty);
			uint32_t bppA{}, bppN{}, bppP{};
			NodeImages img{ node.gridX, node.gridZ, ReadbackTexture(active.surfaceAlbedo, bppA), ReadbackTexture(active.surfaceNormal, bppN), ReadbackTexture(active.surfaceParams, bppP) };
			ASSERT_EQ(bppA, 4u); ASSERT_EQ(bppN, 2u); ASSERT_EQ(bppP, 4u);

			// 参照の ID 取得: 拡張範囲(-1..257)は LOD0 グローバル座標へ写す(隣ノード = 同じ関数。GPU 側は隣ノードの
			// テクスチャから読むが、値は同じ GlobalId)。隣が無い側(地形の端)は clamp。角(両軸外)は GPU と同じ規則 = X 側優先で
			// 隣を見て Z を clamp するのではなく、GPU は「X が外なら X 隣に切替、Z は自ノード内 clamp」。参照もそれに合わせる。
			const int32_t baseX{ node.gridX * static_cast<int32_t>(kQ) };
			const int32_t baseZ{ node.gridZ * static_cast<int32_t>(kQ) };
			const bool hasNegX{ node.gridX > 0 }, hasPosX{ node.gridX < 1 }, hasNegZ{ node.gridZ > 0 }, hasPosZ{ node.gridZ < 1 };
			const auto fetchId{ [&](int32_t ix, int32_t iz) -> uint32_t {
				bool switchedX{ false };
				if (ix < 0) { if (hasNegX) { switchedX = true; } else { ix = 0; } }
				else if (ix > static_cast<int32_t>(kQ)) { if (hasPosX) { switchedX = true; } else { ix = static_cast<int32_t>(kQ); } }
				if (iz < 0) { if (!switchedX && hasNegZ) { } else { iz = 0; } }
				else if (iz > static_cast<int32_t>(kQ)) { if (!switchedX && hasPosZ) { } else { iz = static_cast<int32_t>(kQ); } }
				return SurfaceTestData::GlobalId(static_cast<uint32_t>(baseX + ix), static_cast<uint32_t>(baseZ + iz));
			} };
			for (uint32_t ty = 0; ty < kSize; ++ty)
			{
				for (uint32_t tx = 0; tx < kSize; ++tx)
				{
					const TerrainSurfaceRefTexel ref{ ComposeTerrainSurfaceTexelRef(static_cast<int32_t>(tx), static_cast<int32_t>(ty),
						kTerrainSurfaceTexels, kTerrainSurfaceGutter, layerSpan, fetchId) };
					const size_t i{ static_cast<size_t>(ty) * kSize + tx };
					const uint8_t* a{ img.albedo.data() + i * 4 };
					const uint8_t* n{ img.normal.data() + i * 2 };
					const uint8_t* p{ img.params.data() + i * 4 };
					const uint8_t expectA[4]{ TerrainSurfaceToUnorm8(ref.albedo[0]), TerrainSurfaceToUnorm8(ref.albedo[1]), TerrainSurfaceToUnorm8(ref.albedo[2]), TerrainSurfaceToUnorm8(ref.height) };
					const uint8_t expectN[2]{ TerrainSurfaceToUnorm8(ref.normalTs[0] * 0.5f + 0.5f), TerrainSurfaceToUnorm8(ref.normalTs[1] * 0.5f + 0.5f) };
					const uint8_t expectP[4]{ TerrainSurfaceToUnorm8(ref.ao), TerrainSurfaceToUnorm8(ref.roughness), TerrainSurfaceToUnorm8(ref.metallic), static_cast<uint8_t>((std::min)(ref.dominantLayer, 255u)) };
					for (int c = 0; c < 4; ++c) maxDiff = (std::max)(maxDiff, std::abs(int{ a[c] } - int{ expectA[c] }));
					for (int c = 0; c < 2; ++c) maxDiff = (std::max)(maxDiff, std::abs(int{ n[c] } - int{ expectN[c] }));
					for (int c = 0; c < 3; ++c) maxDiff = (std::max)(maxDiff, std::abs(int{ p[c] } - int{ expectP[c] }));
					if (p[3] != expectP[3])
					{
						ADD_FAILURE() << "優勢層が不一致 node(" << node.gridX << "," << node.gridZ << ") texel(" << tx << "," << ty << ") gpu=" << int{ p[3] } << " ref=" << int{ expectP[3] };
						return;
					}
					++checked;
				}
			}
			images.push_back(std::move(img));
		}
		EXPECT_LE(maxDiff, 1) << "GPU 合成と CPU 参照の最大差(LSB)";
		std::printf("[surface] texels checked=%zu maxDiff=%d LSB\n", checked, maxDiff);

		// ガター一致: ノード (0,0) の右ガター列 (x=513) == ノード (1,0) の最初の内側列 (x=1)。角(y=0, 513)は除く。
		const auto find{ [&](int32_t gx, int32_t gz) -> const NodeImages* {
			for (const NodeImages& img : images) if (img.gx == gx && img.gz == gz) return &img;
			return nullptr;
		} };
		const NodeImages* left{ find(0, 0) };
		const NodeImages* right{ find(1, 0) };
		const NodeImages* bottom{ find(0, 1) };
		ASSERT_NE(left, nullptr); ASSERT_NE(right, nullptr); ASSERT_NE(bottom, nullptr);
		size_t gutterMismatch{ 0 };
		for (uint32_t y = 1; y < kSize - 1; ++y)
		{
			const size_t l{ static_cast<size_t>(y) * kSize + (kSize - 1) };
			const size_t r{ static_cast<size_t>(y) * kSize + 1 };
			if (std::memcmp(left->albedo.data() + l * 4, right->albedo.data() + r * 4, 4) != 0
				|| std::memcmp(left->params.data() + l * 4, right->params.data() + r * 4, 4) != 0) ++gutterMismatch;
			// (0,0) の下ガター行 (y=513) == (0,1) の最初の内側行 (y=1)
			const size_t b{ static_cast<size_t>(kSize - 1) * kSize + y };
			const size_t t{ static_cast<size_t>(1) * kSize + y };
			if (std::memcmp(left->albedo.data() + b * 4, bottom->albedo.data() + t * 4, 4) != 0) ++gutterMismatch;
		}
		EXPECT_EQ(gutterMismatch, 0u) << "ガターと隣ノードの内側が一致しない";

		// 再合成しない(カメラ移動だけでは surfaceDirty が立たない)。
		RunFrame(Vector3f{ 100.0f, 60.0f, 120.0f });
		for (const TerrainActiveNode& active : _terrain->GetInstance(handle)->active)
		{
			EXPECT_FALSE(active.surfaceDirty);
		}
		_terrain->Release(handle);
	}
}
