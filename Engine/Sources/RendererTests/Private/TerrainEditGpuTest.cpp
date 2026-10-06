#include <ZnRenderer/TerrainEditSession.h>
#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnTerrainCook/BrushApply.h>
#include <ZnTerrainCook/EditLayerCompose.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

// 地形 編集セッション(GPU 合成 → WorldData 再計算 → 祖先間引き)が cook の純関数と **バイト一致** することを固定する
// (ProceduralLandscape.md §9 L1「GPU 合成 == cook バイト一致」)。3×2 セクタ(2 冪で割り切れない = 欠け象限の
// フォールバック込み)、LOD 3 段、ランダムな Paint 差分を 2 セクタに書く。
namespace
{
	using namespace zen;

	constexpr uint32_t kN{ kTerrainSamplesPerNode };
	constexpr uint32_t kSectorsX{ 3 }, kSectorsZ{ 2 }, kLodCount{ 3 };
	constexpr uint32_t kW{ kSectorsX * kTerrainQuadsPerNode + 1 }, kH{ kSectorsZ * kTerrainQuadsPerNode + 1 };
	constexpr float kSpacing{ kTerrainSampleSpacingMeters };
	constexpr float kSectorSize{ kSpacing * kTerrainQuadsPerNode };
	constexpr float kQuantOffset{ -20.0f }, kQuantScale{ 80.0f }; // product の量子化範囲(固定 = 編集で範囲を変えない契約)

	std::vector<float> MakeField()
	{
		std::vector<float> f(static_cast<size_t>(kW) * kH);
		for (uint32_t z = 0; z < kH; ++z)
			for (uint32_t x = 0; x < kW; ++x)
				f[z * kW + x] = 12.0f * std::sin(x * 0.021f) + 7.0f * std::cos(z * 0.017f) + x * 0.003f;
		return f;
	}

	/** cook と同じ経路で「ノード群(高さ u16 / Slope / Curvature)」を作る CPU 参照。 */
	struct CpuReference final
	{
		TerrainNodeBuild nodes{};
		std::vector<std::vector<uint16_t>> heightsU16{};
		TerrainWorldDataNodeBuild worldData{};

		void Build(const std::vector<float>& field)
		{
			nodes = BuildTerrainNodes(field.data(), kW, kH, nullptr, kSectorsX, kSectorsZ, kLodCount);
			heightsU16.resize(nodes.nodes.size());
			for (size_t n = 0; n < nodes.nodes.size(); ++n)
			{
				float mn{}, mx{};
				QuantizeTerrainHeights(Span<const float>{ nodes.nodeHeights[n].data(), nodes.nodeHeights[n].size() },
					kQuantOffset, kQuantScale, heightsU16[n], mn, mx);
			}
			std::vector<uint8_t> slope(field.size()), curv(field.size());
			BuildTerrainWorldDataField(field.data(), kW, kH, kSpacing, slope.data(), curv.data());
			worldData = BuildTerrainWorldDataNodes(nodes, kSectorsX, kSectorsZ, kLodCount, slope.data(), curv.data(), kW, kH);
		}
	};

	class TerrainEditGpuTest : public ::testing::Test
	{
	protected:
		// 既定はデバッグレイヤだけ(GBV は 1 件あたり数百 ms〜秒増える)。GBV 付きの代表は TerrainEditGbvTest。
		[[nodiscard]] virtual rhi::ValidationLevel GetValidationLevel() const { return rhi::ValidationLevel::DebugLayer; }

		void SetUp() override
		{
			_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = GetValidationLevel(), .rootSignature = zen::MakeGlobalRootSignatureDesc() });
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
			_terrainFeature = std::make_unique<TerrainFeature>(*_device, *_uploads, *_shaders, *_psoCache, *_materialShaders, *_meshFeature);
			_session = std::make_unique<TerrainEditSession>(*_device, *_uploads, *_shaders, *_psoCache, *_terrainFeature);
		}

		void TearDown() override
		{
			if (!_device) return;
			_device->WaitIdle();
			_session.reset();
			_terrainFeature.reset();
			if (_resource) { _resource->Destroy(*_device); _resource.reset(); }
			_meshFeature.reset();
			_materialShaders.reset();
			_materials.reset();
			_uploads.reset();
			_psoCache.reset();
			_pool.reset();
			for (const String& message : _device->DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) continue;
				ADD_FAILURE() << text;
			}
		}

		/** CPU 参照のノード群から TerrainRenderResource を作る(cooked と同じ内容)。 */
		void CreateResource(const CpuReference& ref)
		{
			_descs.clear();
			_descs.resize(ref.nodes.nodes.size());
			for (size_t n = 0; n < ref.nodes.nodes.size(); ++n)
			{
				const TerrainNodeRecord& rec{ ref.nodes.nodes[n] };
				TerrainNodeDesc& d{ _descs[n] };
				d.lod = rec.lod; d.gridX = rec.gridX; d.gridZ = rec.gridZ;
				d.minHeight = rec.minHeight; d.maxHeight = rec.maxHeight; d.childBase = rec.childBase;
				d.heights = Span<const uint16_t>{ ref.heightsU16[n].data(), ref.heightsU16[n].size() };
				d.slope = Span<const uint8_t>{ ref.worldData.layers[0][n].data(), ref.worldData.layers[0][n].size() };
				d.curvature = Span<const uint8_t>{ ref.worldData.layers[1][n].data(), ref.worldData.layers[1][n].size() };
			}
			TerrainRenderView view{};
			view.sampleSpacing = kSpacing;
			view.heightOffset = kQuantOffset;
			view.heightScale = kQuantScale;
			view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
			view.lodCount = kLodCount; view.rootCount = 1;
			view.nodes = Span<const TerrainNodeDesc>{ _descs.data(), _descs.size() };
			_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, view);
			ASSERT_NE(_resource, nullptr);
			_uploads->Flush();
		}

		void RunEditPasses()
		{
			_uploads->Flush();
			RenderGraph graph{ *_device, *_pool };
			_session->AddPasses(graph);
			graph.Compile();
			const rhi::SyncPoint sync{ graph.Execute() };
			_device->WaitCpu(sync);
		}

		std::vector<uint8_t> ReadbackTexture(const rhi::TextureHandle texture, const uint32_t bytesPerPixel, const uint32_t slice = 0)
		{
			const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
			const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
			rhi::BufferDesc readbackDesc{};
			readbackDesc.sizeInBytes = layout.totalBytes;
			readbackDesc.usage = rhi::BufferUsage::CopyDst;
			readbackDesc.memory = rhi::MemoryAccess::Readback;
			readbackDesc.debugName = u8"TerrainEditTestReadback";
			const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };
			{
				RenderGraph graph{ *_device, *_pool };
				const RGTextureHandle src{ graph.ImportTexture(u8"ReadSrc", texture, desc, rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				const RGBufferHandle dst{ graph.ImportBuffer(u8"ReadDst", readback, readbackDesc, rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData final { RGTextureSRV src{}; };
				(void)graph.AddComputePass<CopyData>(u8"TerrainEditTestReadback",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.src = builder.Read(graph.CreateSRV(src), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(dst, rhi::PipelineAccess::CopyDst);
					},
					[readback, src, slice](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(src), 0, slice);
					});
				graph.Compile();
				const rhi::SyncPoint sync{ graph.Execute() };
				_device->WaitCpu(sync);
			}
			std::vector<uint8_t> pixels(static_cast<size_t>(desc.width) * desc.height * bytesPerPixel);
			const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t y = 0; y < desc.height; ++y)
			{
				std::memcpy(pixels.data() + static_cast<size_t>(y) * desc.width * bytesPerPixel,
					mapped + static_cast<size_t>(y) * layout.rowPitchInBytes, static_cast<size_t>(desc.width) * bytesPerPixel);
			}
			_device->DestroyBuffer(readback);
			return pixels;
		}

		/** 全ノードの高さ/Slope/Curvature テクスチャが CPU 参照とバイト一致。 */
		void ExpectNodesMatch(const CpuReference& ref, const char* label)
		{
			const Span<const TerrainNodeRenderResource> nodes{ _resource->Nodes() };
			ASSERT_EQ(nodes.size(), ref.nodes.nodes.size());
			size_t heightMismatch{ 0 }, slopeMismatch{ 0 }, curvMismatch{ 0 };
			for (size_t n = 0; n < nodes.size(); ++n)
			{
				const std::vector<uint8_t> h{ ReadbackTexture(nodes[n].height, 2, nodes[n].slice) }; // 層の配列の 1 スライス
				std::vector<uint16_t> hu(kN * kN);
				std::memcpy(hu.data(), h.data(), hu.size() * 2);
				for (size_t i = 0; i < hu.size(); ++i) heightMismatch += hu[i] != ref.heightsU16[n][i];
				const std::vector<uint8_t> s{ ReadbackTexture(nodes[n].slope, 1, nodes[n].slice) };
				for (size_t i = 0; i < s.size(); ++i) slopeMismatch += s[i] != ref.worldData.layers[0][n][i];
				const std::vector<uint8_t> c{ ReadbackTexture(nodes[n].curvature, 1, nodes[n].slice) };
				for (size_t i = 0; i < c.size(); ++i) curvMismatch += c[i] != ref.worldData.layers[1][n][i];
			}
			std::printf("[terrain-edit] %s: nodes=%zu height mismatches=%zu slope=%zu curvature=%zu\n",
				label, nodes.size(), heightMismatch, slopeMismatch, curvMismatch);
			EXPECT_EQ(heightMismatch, 0u) << label;
			EXPECT_EQ(slopeMismatch, 0u) << label;
			EXPECT_EQ(curvMismatch, 0u) << label;
		}

		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<RenderGraphResourcePool> _pool{};
		std::unique_ptr<ShaderLibrary> _shaders{};
		std::unique_ptr<PsoCache> _psoCache{};
		std::unique_ptr<GpuUploadManager> _uploads{};
		std::unique_ptr<MaterialSystem> _materials{};
		std::unique_ptr<MaterialShaderCache> _materialShaders{};
		std::unique_ptr<MeshFeature> _meshFeature{};
		std::unique_ptr<TerrainFeature> _terrainFeature{};
		std::unique_ptr<TerrainEditSession> _session{};
		std::unique_ptr<TerrainRenderResource> _resource{};
		std::vector<TerrainNodeDesc> _descs{};
	};

	// GPU-based validation(GBV)付きで回す代表。スレッドごとに隣接セクタ / 子ノードの SRV を選ぶ nonuniform 参照
	// (TerrainBrushApply の Smooth・TerrainEditDownsample・TerrainWorldDataGen)を GBV で見る(ERROR 1451)。
	class TerrainEditGbvTest : public TerrainEditGpuTest
	{
	protected:
		[[nodiscard]] rhi::ValidationLevel GetValidationLevel() const override { return rhi::ValidationLevel::Full; }
	};

	TEST_F(TerrainEditGbvTest, ComposeWorldDataAndAncestorsMatchCookByteExact)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);

		// LOD0 セクタ順(z 外側 x 内側)の float 連結 = 物理 chunk と同じ形。
		std::vector<float> lod0{};
		for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
		{
			if (base.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), base.nodes.nodeHeights[n].begin(), base.nodes.nodeHeights[n].end());
		}
		const float heightAlpha{ 0.75f }, heightUnit{ 0.02f };
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, heightAlpha, heightUnit));

		// 差分なしの初回合成 = cooked と同一(ノード書き換えで絵が変わらない)。
		RunEditPasses();
		ExpectNodesMatch(base, "no-delta");

		// Paint 差分: セクタ (1,0) と (2,1) にランダム int16 を全体場へ書き(共有境界は後勝ち)、
		// 全セクタのテクスチャをその全体場のスライスで上げる(= cook と同じ「1 つの全体場」を GPU も見る)。
		std::mt19937 rng{ 777u };
		std::uniform_int_distribution<int32_t> dv{ -600, 600 };
		std::vector<int16_t> deltaField(baseField.size(), 0);
		const uint32_t targets[2][2]{ { 1, 0 }, { 2, 1 } };
		for (const auto& t : targets)
			for (uint32_t j = 0; j < kN; ++j)
				for (uint32_t i = 0; i < kN; ++i)
					deltaField[(t[1] * kTerrainQuadsPerNode + j) * kW + t[0] * kTerrainQuadsPerNode + i] = static_cast<int16_t>(dv(rng));
		for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
			for (uint32_t sx = 0; sx < kSectorsX; ++sx)
			{
				std::vector<int16_t> sectorDelta(kN * kN);
				for (uint32_t j = 0; j < kN; ++j)
					for (uint32_t i = 0; i < kN; ++i)
						sectorDelta[j * kN + i] = deltaField[(sz * kTerrainQuadsPerNode + j) * kW + sx * kTerrainQuadsPerNode + i];
				_session->UploadDelta(sx, sz, Span<const int16_t>{ sectorDelta.data(), sectorDelta.size() });
			}
		RunEditPasses();

		std::vector<float> composedField(baseField.size());
		TerrainEditLayerInput layer{};
		layer.heightAlpha = heightAlpha;
		layer.heightUnit = heightUnit;
		layer.heightDelta = deltaField.data();
		ComposeTerrainEditLayers(baseField.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ &layer, 1 }, composedField.data(), nullptr);
		CpuReference edited{};
		edited.Build(composedField);
		ExpectNodesMatch(edited, "with-delta");

		// 読み戻し: composed(float32)が CPU 合成と一致、delta が書いた値と一致。
		std::vector<float> composedSector{};
		ASSERT_TRUE(_session->ReadbackComposed(1, 0, composedSector));
		size_t composedMismatch{ 0 };
		for (uint32_t j = 0; j < kN; ++j)
			for (uint32_t i = 0; i < kN; ++i)
				composedMismatch += composedSector[j * kN + i] != composedField[(0 * kTerrainQuadsPerNode + j) * kW + 1 * kTerrainQuadsPerNode + i];
		EXPECT_EQ(composedMismatch, 0u);
		std::vector<int16_t> deltaBack{};
		ASSERT_TRUE(_session->ReadbackDelta(2, 1, deltaBack));
		size_t deltaMismatch{ 0 };
		for (uint32_t j = 0; j < kN; ++j)
			for (uint32_t i = 0; i < kN; ++i)
				deltaMismatch += deltaBack[j * kN + i] != deltaField[(1 * kTerrainQuadsPerNode + j) * kW + 2 * kTerrainQuadsPerNode + i];
		EXPECT_EQ(deltaMismatch, 0u);

		// dirty 伝播: cut 中のノードに MarkNodeDirty が届く(インスタンスを 1 つ置き、カメラを近づけて cut を作る)。
		const TerrainHandle handle{ _terrainFeature->Acquire(*_resource, Matrix44f::Identity, 1, 1.0f) };
		_terrainFeature->UpdateLod(Vector3f{ 200.0f, 50.0f, 100.0f }, 1);
		const TerrainInstance* instance{ _terrainFeature->GetInstance(handle) };
		ASSERT_NE(instance, nullptr);
		ASSERT_FALSE(instance->active.empty());
		{
			RenderGraph graph{ *_device, *_pool };
			_materials->Flush(graph);
			_terrainFeature->AddPasses(graph, 1); // dirty を消化
			_uploads->Flush();
			graph.Compile();
			graph.Execute();
			_device->WaitIdle();
		}
		for (const TerrainActiveNode& active : instance->active) EXPECT_FALSE(active.dirty);
		_session->MarkSectorDirty(1, 0);
		RunEditPasses();
		bool anyDirty{ false };
		for (const TerrainActiveNode& active : instance->active) anyDirty |= active.dirty && active.surfaceDirty;
		EXPECT_TRUE(anyDirty);
		_terrainFeature->Release(handle);
		_session->End();
	}

	TEST_F(TerrainEditGpuTest, BrushStrokeMatchesCpuReferenceByteExact)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		std::vector<float> lod0{};
		for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
		{
			if (base.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), base.nodes.nodeHeights[n].begin(), base.nodes.nodeHeights[n].end());
		}
		const float heightAlpha{ 0.8f }, heightUnit{ 0.01f };
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, heightAlpha, heightUnit));
		RunEditPasses();

		// 3 モード × セクタ境界をまたぐストローク(x=128 付近 = セクタ (0,*)/(1,*) の共有列を含む)。
		const Vector3f translation{ 5.0f, 2.0f, -3.0f }; // entity 平行移動込みで一致すること
		TerrainBrushParams params{};
		params.heightAlpha = heightAlpha;
		params.heightUnit = heightUnit;
		params.radius = 9.5f;
		params.hardness = 0.35f;
		params.strength = 0.7f;
		params.targetHeight = 12.0f;
		const TerrainBrushMode modes[]{ TerrainBrushMode::Raise, TerrainBrushMode::Lower, TerrainBrushMode::Flatten };
		std::vector<std::vector<int16_t>> cpuDelta(static_cast<size_t>(kSectorsX) * kSectorsZ, std::vector<int16_t>(kN * kN, 0));
		for (int pass = 0; pass < 3; ++pass)
		{
			params.mode = modes[pass];
			std::vector<TerrainBrushStamp> stamps{};
			for (int i = 0; i < 12; ++i)
			{
				stamps.push_back(TerrainBrushStamp{ translation.GetX() + 118.0f + i * 1.7f, translation.GetZ() + 120.0f + i * 0.9f, 0.5f + 0.04f * i });
			}
			_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, translation);
			RunEditPasses();
			// CPU 参照: 影響セクタ全てに同じストロークを適用(AABB 判定は同じ規則)。
			for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
				for (uint32_t sx = 0; sx < kSectorsX; ++sx)
				{
					const float ox{ translation.GetX() + sx * kSectorSize }, oz{ translation.GetZ() + sz * kSectorSize };
					bool overlaps{ false };
					for (const TerrainBrushStamp& st : stamps)
					{
						overlaps |= st.x + params.radius >= ox && st.x - params.radius <= ox + kSectorSize
							&& st.z + params.radius >= oz && st.z - params.radius <= oz + kSectorSize;
					}
					if (!overlaps) continue;
					const size_t node{ [&]() { for (size_t n = 0; n < base.nodes.nodes.size(); ++n) if (base.nodes.nodes[n].lod == 0 && base.nodes.nodes[n].gridX == static_cast<int32_t>(sx) && base.nodes.nodes[n].gridZ == static_cast<int32_t>(sz)) return n; return SIZE_MAX; }() };
					ASSERT_NE(node, SIZE_MAX);
					ApplyTerrainBrushToSector(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, ox, oz, kSpacing,
						base.nodes.nodeHeights[node].data(), cpuDelta[sz * kSectorsX + sx].data());
				}
		}
		size_t mismatch{ 0 }, nonZero{ 0 };
		for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
			for (uint32_t sx = 0; sx < kSectorsX; ++sx)
			{
				std::vector<int16_t> gpu{};
				ASSERT_TRUE(_session->ReadbackDelta(sx, sz, gpu));
				const std::vector<int16_t>& cpu{ cpuDelta[sz * kSectorsX + sx] };
				for (size_t i = 0; i < gpu.size(); ++i)
				{
					if (gpu[i] != cpu[i])
					{
						EXPECT_LE(std::abs(static_cast<int>(gpu[i]) - static_cast<int>(cpu[i])), 1) << "sector " << sx << "," << sz << " texel " << i;
					}
					if (gpu[i] != cpu[i] && mismatch < 8)
					{
						std::printf("[terrain-brush] mismatch sector(%u,%u) texel(%zu,%zu) gpu=%d cpu=%d\n", sx, sz, i % kN, i / kN, gpu[i], cpu[i]);
					}
					mismatch += gpu[i] != cpu[i];
					nonZero += cpu[i] != 0;
				}
			}
		std::printf("[terrain-brush] nonZero=%zu mismatches=%zu\n", nonZero, mismatch);
		// ブラシは GPU が正本(読み戻した delta がそのまま保存され、cook はその delta から合成する = 合成〜間引きは
		// バイト一致契約)。CPU 参照との比較は式の同一性の検査で、丸め境界(.5)の 1 LSB 差だけを許容する(≤ 0.1%)。
		EXPECT_GT(nonZero, 1000u);
		EXPECT_LE(mismatch, nonZero / 1000u + 1u);
		EXPECT_FALSE(_session->TouchedSectors().empty());
		_session->End();
	}

	// §13.13 ブラシの選択肢: フォールオフ(Linear)+ 形(Alpha マスク・回転)+ 蓄積上限(同じストロークの 2 ディスパッチにまたがる基準)が
	// CPU 参照(BrushApply.h)と一致し、上限がストロークごとにリセットされる。
	TEST_F(TerrainEditGpuTest, BrushOptionsMatchCpuReference)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		std::vector<float> lod0{};
		for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
		{
			if (base.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), base.nodes.nodeHeights[n].begin(), base.nodes.nodeHeights[n].end());
		}
		const float heightAlpha{ 0.8f }, heightUnit{ 0.01f };
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, heightAlpha, heightUnit));
		RunEditPasses();

		// マスク 16×16: 左は 0、右は 255 から縦に減る勾配(回転で向きが変わる = 回転の式も比べる)。
		constexpr uint32_t kMask{ 16 };
		std::vector<uint8_t> maskBytes(kMask * kMask);
		for (uint32_t y = 0; y < kMask; ++y)
			for (uint32_t x = 0; x < kMask; ++x)
				maskBytes[y * kMask + x] = x < kMask / 2 ? 0u : static_cast<uint8_t>(255u - y * 12u);
		_session->SetBrushMask(Span<const uint8_t>{ maskBytes.data(), maskBytes.size() }, kMask, kMask);
		ASSERT_TRUE(_session->HasBrushMask());
		const TerrainBrushMask mask{ maskBytes.data(), kMask, kMask };

		const Vector3f translation{ 5.0f, 2.0f, -3.0f };
		TerrainBrushParams params{};
		params.mode = TerrainBrushMode::Raise;
		params.heightAlpha = heightAlpha;
		params.heightUnit = heightUnit;
		params.radius = 9.5f;
		params.hardness = 0.35f;
		params.strength = 0.7f;
		params.falloff = TerrainBrushFalloff::Linear;
		params.shape = TerrainBrushShape::Alpha;
		params.maskRotation = 0.6f;
		params.buildup = 0.25f; // m = 25 delta 単位
		const uint32_t limitUnits{ static_cast<uint32_t>(std::lround(params.buildup / heightUnit)) };

		const auto makeStamps = [&](float offset)
		{
			std::vector<TerrainBrushStamp> stamps{};
			for (int i = 0; i < 12; ++i)
			{
				stamps.push_back(TerrainBrushStamp{ translation.GetX() + 118.0f + offset + i * 1.7f, translation.GetZ() + 120.0f + i * 0.9f, 0.5f + 0.04f * i });
			}
			return stamps;
		};
		const auto nodeOf = [&](uint32_t sx, uint32_t sz)
		{
			for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
				if (base.nodes.nodes[n].lod == 0 && base.nodes.nodes[n].gridX == static_cast<int32_t>(sx) && base.nodes.nodes[n].gridZ == static_cast<int32_t>(sz)) return n;
			return SIZE_MAX;
		};
		const auto applyCpu = [&](std::vector<std::vector<int16_t>>& cpuDelta, const std::vector<std::vector<int16_t>>& start, const std::vector<TerrainBrushStamp>& stamps)
		{
			for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
				for (uint32_t sx = 0; sx < kSectorsX; ++sx)
				{
					const float ox{ translation.GetX() + sx * kSectorSize }, oz{ translation.GetZ() + sz * kSectorSize };
					bool overlaps{ false };
					for (const TerrainBrushStamp& st : stamps)
					{
						overlaps |= st.x + params.radius >= ox && st.x - params.radius <= ox + kSectorSize
							&& st.z + params.radius >= oz && st.z - params.radius <= oz + kSectorSize;
					}
					if (!overlaps) continue;
					const size_t node{ nodeOf(sx, sz) };
					ASSERT_NE(node, SIZE_MAX);
					ApplyTerrainBrushToSector(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, ox, oz, kSpacing,
						base.nodes.nodeHeights[node].data(), cpuDelta[sz * kSectorsX + sx].data(), nullptr, &mask, start[sz * kSectorsX + sx].data());
				}
		};
		const auto compare = [&](const std::vector<std::vector<int16_t>>& cpuDelta, const char* label, size_t& outNonZero, int32_t& outMaxAbs)
		{
			size_t mismatch{ 0 }, nonZero{ 0 };
			int32_t maxAbs{ 0 };
			for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
				for (uint32_t sx = 0; sx < kSectorsX; ++sx)
				{
					std::vector<int16_t> gpu{};
					ASSERT_TRUE(_session->ReadbackDelta(sx, sz, gpu));
					const std::vector<int16_t>& cpu{ cpuDelta[sz * kSectorsX + sx] };
					for (size_t i = 0; i < gpu.size(); ++i)
					{
						if (gpu[i] != cpu[i])
						{
							EXPECT_LE(std::abs(static_cast<int>(gpu[i]) - static_cast<int>(cpu[i])), 1) << label << " sector " << sx << "," << sz << " texel " << i;
						}
						mismatch += gpu[i] != cpu[i];
						nonZero += cpu[i] != 0;
						maxAbs = (std::max)(maxAbs, std::abs(static_cast<int32_t>(gpu[i])));
					}
				}
			std::printf("[terrain-brush-options] %s nonZero=%zu mismatches=%zu maxAbs=%d\n", label, nonZero, mismatch, maxAbs);
			EXPECT_LE(mismatch, nonZero / 1000u + 1u) << label;
			outNonZero = nonZero;
			outMaxAbs = maxAbs;
		};

		// ストローク 1 = 2 ディスパッチ(同じ場所を 2 回)。上限の基準はストローク開始時(0)なので |delta| ≤ 25(+丸め 1)。
		std::vector<std::vector<int16_t>> cpuDelta(static_cast<size_t>(kSectorsX) * kSectorsZ, std::vector<int16_t>(kN * kN, 0));
		std::vector<std::vector<int16_t>> strokeStart{ cpuDelta };
		_session->BeginStroke();
		for (int pass = 0; pass < 2; ++pass)
		{
			const std::vector<TerrainBrushStamp> stamps{ makeStamps(pass * 0.4f) };
			_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, translation);
			RunEditPasses();
			applyCpu(cpuDelta, strokeStart, stamps);
		}
		size_t nonZero1{ 0 };
		int32_t maxAbs1{ 0 };
		compare(cpuDelta, "stroke1", nonZero1, maxAbs1);
		EXPECT_GT(nonZero1, 500u);
		EXPECT_LE(maxAbs1, static_cast<int32_t>(limitUnits) + 1);
		EXPECT_GE(maxAbs1, static_cast<int32_t>(limitUnits) - 1); // 上限に当たっている(強さ 0.7 m × 2 ディスパッチ ≫ 0.25 m)

		// マスクの左半分 = 0: 回転後にマスクの左側へ写るテクセルは動かない(CPU と同じ判定なので一致検査で担保。ここでは非ゼロが円の一部に限られることを見る)。
		size_t insideRadius{ 0 };
		{
			const std::vector<TerrainBrushStamp> stamps{ makeStamps(0.0f) };
			for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
				for (uint32_t sx = 0; sx < kSectorsX; ++sx)
					for (uint32_t j = 0; j < kN; ++j)
						for (uint32_t i = 0; i < kN; ++i)
						{
							const float x{ translation.GetX() + sx * kSectorSize + i * kSpacing }, z{ translation.GetZ() + sz * kSectorSize + j * kSpacing };
							bool inside{ false };
							for (const TerrainBrushStamp& st : stamps)
							{
								const float dx{ x - st.x }, dz{ z - st.z };
								inside |= dx * dx + dz * dz < params.radius * params.radius;
							}
							insideRadius += inside;
						}
		}
		EXPECT_LT(nonZero1, insideRadius * 9 / 10) << "mask should zero part of the stroke (12 stamps overlap, so the union hides most of the left halves)";

		// ストローク 2 = 上限がリセットされ、さらに ±25 動ける(基準 = ストローク 1 の結果)。
		strokeStart = cpuDelta;
		_session->BeginStroke();
		{
			const std::vector<TerrainBrushStamp> stamps{ makeStamps(0.0f) };
			_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, translation);
			RunEditPasses();
			applyCpu(cpuDelta, strokeStart, stamps);
		}
		size_t nonZero2{ 0 };
		int32_t maxAbs2{ 0 };
		compare(cpuDelta, "stroke2", nonZero2, maxAbs2);
		EXPECT_GE(maxAbs2, static_cast<int32_t>(limitUnits) * 2 - 2);
		EXPECT_LE(maxAbs2, static_cast<int32_t>(limitUnits) * 2 + 2);
		_session->SetBrushMask(Span<const uint8_t>{}, 0, 0);
		EXPECT_FALSE(_session->HasBrushMask());
		_session->End();
	}

	// RenderTerrainSystem: Invalidate で退役した世代は Resolve しても再生成されない(旧 ResTerrain を握った参照者が復活させない)。
	// 新しい世代は生成できる。Find は生成しない。
	TEST_F(TerrainEditGpuTest, RetiredGenerationIsNeverResolvedAgain)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base); // _descs を作るため(view の中身)
		TerrainRenderView view{};
		view.sampleSpacing = kSpacing;
		view.heightOffset = kQuantOffset;
		view.heightScale = kQuantScale;
		view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
		view.lodCount = kLodCount; view.rootCount = 1;
		view.nodes = Span<const TerrainNodeDesc>{ _descs.data(), _descs.size() };

		RenderTerrainSystem system{ *_device, *_uploads, *_materials };
		const Guid id{ Guid::Generate() };
		const RenderAssetKey gen1{ id, 1 };
		EXPECT_EQ(system.Find(gen1), nullptr); // Find は生成しない
		const TerrainRenderResource* first{ system.Resolve(gen1, view) };
		ASSERT_NE(first, nullptr);
		EXPECT_EQ(system.Find(gen1), first);
		EXPECT_EQ(system.Count(), 1u);

		EXPECT_TRUE(system.Invalidate(id));
		EXPECT_EQ(system.Count(), 0u);
		EXPECT_TRUE(system.IsSupersededGeneration(gen1));
		EXPECT_EQ(system.Resolve(gen1, view), nullptr); // 退役した世代は復活しない
		EXPECT_EQ(system.Count(), 0u);

		const RenderAssetKey gen2{ id, 2 };
		EXPECT_FALSE(system.IsSupersededGeneration(gen2));
		const TerrainRenderResource* second{ system.Resolve(gen2, view) };
		ASSERT_NE(second, nullptr);
		EXPECT_EQ(system.Count(), 1u);
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired();
		EXPECT_TRUE(system.Invalidate(id));
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired();
		system.DrainRetired();
	}

	// Supersede(reload)は退役ではない: 保持されている旧世代は Find 可・破棄されない。保持 0 になった世代を DrainRetired が
	// 退役させ(リスナー通知)、その次の DrainRetired で実破棄する。Supersede 後は旧世代の再生成だけが禁止される。
	// (ResourceGenerationSwap.md §2.6 = 保持そのものを根拠にする)
	TEST_F(TerrainEditGpuTest, SupersededGenerationLivesWhileHeld)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		TerrainRenderView view{};
		view.sampleSpacing = kSpacing;
		view.heightOffset = kQuantOffset;
		view.heightScale = kQuantScale;
		view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
		view.lodCount = kLodCount; view.rootCount = 1;
		view.nodes = Span<const TerrainNodeDesc>{ _descs.data(), _descs.size() };

		RenderTerrainSystem system{ *_device, *_uploads, *_materials };
		const Guid id{ Guid::Generate() };
		const RenderAssetKey gen1{ id, 1 };
		const RenderAssetKey gen2{ id, 2 };
		const TerrainRenderResource* first{ system.Resolve(gen1, view) };
		ASSERT_NE(first, nullptr);
		uint32_t retired{ 0 };
		const uint32_t token{ system.AddRetireListener([&retired](const TerrainRenderResource&) { ++retired; }) };

		// 保持(インスタンス相当)。コピーで +1、破棄で −1。
		TerrainGenerationRef holdA{ system.Hold(*first) };
		EXPECT_TRUE(static_cast<bool>(holdA));
		EXPECT_EQ(system.HoldCount(*first), 1u);
		{
			const TerrainGenerationRef holdB{ holdA };
			EXPECT_EQ(system.HoldCount(*first), 2u);
		}
		EXPECT_EQ(system.HoldCount(*first), 1u);

		// reload = Supersede: 旧世代は Find 可・Resolve は既存を返す・退役しない。再生成だけ禁止。
		EXPECT_TRUE(system.Supersede(id));
		EXPECT_TRUE(system.IsSupersededGeneration(gen1));
		EXPECT_FALSE(system.IsSupersededGeneration(gen2));
		EXPECT_EQ(system.Find(gen1), first);
		EXPECT_EQ(system.Resolve(gen1, view), first);
		system.DrainRetired();
		EXPECT_EQ(system.Count(), 1u);
		EXPECT_EQ(retired, 0u);
		EXPECT_EQ(system.Find(gen1), first); // 保持中は生きている

		// 新世代は生成できる(旧世代と共存)。
		const TerrainRenderResource* second{ system.Resolve(gen2, view) };
		ASSERT_NE(second, nullptr);
		EXPECT_EQ(system.Count(), 2u);
		TerrainGenerationRef holdNew{ system.Hold(*second) };

		// 保持を手放す → 次の DrainRetired で退役(リスナー通知・Find 不可)→ その次で実破棄。
		holdA.Reset();
		EXPECT_EQ(system.HoldCount(*first), 0u);
		EXPECT_EQ(system.Count(), 2u);
		system.DrainRetired();
		EXPECT_EQ(retired, 1u);
		EXPECT_EQ(system.Count(), 1u);
		EXPECT_EQ(system.Find(gen1), nullptr);
		EXPECT_EQ(system.Resolve(gen1, view), nullptr); // 退役後も復活しない
		EXPECT_EQ(system.Find(gen2), second);          // 新世代は保持中 = 影響なし
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired(); // 実破棄

		// 所有外(退役済み)の Hold は空。
		holdNew.Reset();
		system.RemoveRetireListener(token);
		EXPECT_TRUE(system.Supersede(id));
		system.DrainRetired();
		EXPECT_EQ(system.Count(), 0u);
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired();
	}

	// 共有トポロジ(§3-6): 同じ寸法の世代は 1 つの GPU 実体を参照する(生成は 1 回)。最後の世代の実破棄で共有も消える。
	TEST_F(TerrainEditGpuTest, SharedTopologyIsCreatedOncePerKey)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		TerrainRenderView view{};
		view.sampleSpacing = kSpacing;
		view.heightOffset = kQuantOffset;
		view.heightScale = kQuantScale;
		view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
		view.lodCount = kLodCount; view.rootCount = 1;
		view.nodes = Span<const TerrainNodeDesc>{ _descs.data(), _descs.size() };

		RenderTerrainSystem system{ *_device, *_uploads, *_materials };
		const Guid id{ Guid::Generate() };
		const RenderTerrainSystem::TopologyKey key{ kSpacing, kQuantOffset, kQuantScale, kLodCount };
		EXPECT_FALSE(system.HasSharedTopology(key));
		const TerrainRenderResource* first{ system.Resolve(RenderAssetKey{ id, 1 }, view) };
		ASSERT_NE(first, nullptr);
		EXPECT_TRUE(system.HasSharedTopology(key));
		EXPECT_EQ(system.SharedTopologyCount(), 1u);
		EXPECT_FALSE(first->OwnsTopology());
		const TerrainRenderResource* second{ system.Resolve(RenderAssetKey{ id, 2 }, view) };
		ASSERT_NE(second, nullptr);
		EXPECT_EQ(system.SharedTopologyCount(), 1u); // 2 世代で 1 実体
		EXPECT_EQ(&first->Topology(0), &second->Topology(0));

		// 寸法が違えば別の実体。
		TerrainRenderView other{ view };
		other.heightScale = kQuantScale * 2.0f;
		const Guid thirdId{ Guid::Generate() };
		const TerrainRenderResource* third{ system.Resolve(RenderAssetKey{ thirdId, 1 }, other) };
		ASSERT_NE(third, nullptr);
		EXPECT_EQ(system.SharedTopologyCount(), 2u);
		EXPECT_NE(&first->Topology(0), &third->Topology(0));

		// 全世代の実破棄で共有も消える(Invalidate → 2 段の DrainRetired)。
		EXPECT_TRUE(system.Invalidate(id));
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired();
		EXPECT_EQ(system.SharedTopologyCount(), 1u); // id の 2 世代が消えた = そのキーは参照 0
		EXPECT_FALSE(system.HasSharedTopology(key));
		EXPECT_TRUE(system.Invalidate(thirdId));
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired();
		EXPECT_EQ(system.SharedTopologyCount(), 0u);
	}

	// 地形レイヤーのテクスチャ SRV を後から書き換える(テクスチャが表示できる / 全 mip が揃う・世代が替わるたびに結線層が
	// 引き直す。VideoMemoryBudget.md §8.2)。変わらなければ書かない・範囲外の層は拒む。
	TEST_F(TerrainEditGpuTest, LayerTexturesCanBeRewrittenAfterCreation)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		TerrainRenderView view{};
		view.sampleSpacing = kSpacing;
		view.heightOffset = kQuantOffset;
		view.heightScale = kQuantScale;
		view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
		view.lodCount = kLodCount; view.rootCount = 1;
		view.nodes = Span<const TerrainNodeDesc>{ _descs.data(), _descs.size() };
		TerrainLayerDesc layers[2]{};
		layers[0].albedoSrv = rhi::InvalidBindlessIndex; // 作成時はまだ表示できない層
		layers[0].normalSrv = rhi::InvalidBindlessIndex;
		layers[0].armSrv = rhi::InvalidBindlessIndex;
		layers[1].albedoSrv = 7;
		view.layers = Span<const TerrainLayerDesc>{ layers, 2 };

		RenderTerrainSystem system{ *_device, *_uploads, *_materials };
		const RenderAssetKey key{ Guid::Generate(), 1 };
		const TerrainRenderResource* resource{ system.Resolve(key, view) };
		ASSERT_NE(resource, nullptr);
		uint32_t albedo{ 0 };
		uint32_t normal{ 0 };
		uint32_t arm{ 0 };
		resource->GetLayerTextures(0, albedo, normal, arm);
		EXPECT_EQ(albedo, rhi::InvalidBindlessIndex);

		EXPECT_TRUE(system.SetLayerTextures(key, 0, 11, 12, 13));
		resource->GetLayerTextures(0, albedo, normal, arm);
		EXPECT_EQ(albedo, 11u);
		EXPECT_EQ(normal, 12u);
		EXPECT_EQ(arm, 13u);
		EXPECT_FALSE(system.SetLayerTextures(key, 0, 11, 12, 13)) << "変わっていないのに書き直した";
		EXPECT_FALSE(system.SetLayerTextures(key, 5, 1, 1, 1)) << "範囲外の層を書いた";
		EXPECT_FALSE(system.SetLayerTextures(RenderAssetKey{ Guid::Generate(), 1 }, 0, 1, 1, 1)) << "未登録の地形を書いた";
		resource->GetLayerTextures(1, albedo, normal, arm);
		EXPECT_EQ(albedo, 7u) << "別の層を書き換えた";
		_uploads->Flush();
		_device->WaitIdle();
		EXPECT_TRUE(system.Invalidate(key.id));
		_uploads->Flush();
		_device->WaitIdle();
		system.DrainRetired();
		system.DrainRetired();
	}

	// Smooth(周囲 5×5 の合成高さの平均へ寄せる・隣のセクタを読む)と Erase(差分を 0 へ寄せる・0 方向の切り捨て)が
	// CPU 参照(BrushApply.h)と一致する。入力 = GPU の読み戻し(差分 / composed)= ブラシの式だけを比べる。
	TEST_F(TerrainEditGbvTest, SmoothAndEraseMatchCpuReference)
	{
		const std::vector<float> baseField{ MakeField() };
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		std::vector<float> lod0{};
		for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
		{
			if (base.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), base.nodes.nodeHeights[n].begin(), base.nodes.nodeHeights[n].end());
		}
		const float heightAlpha{ 0.8f }, heightUnit{ 0.01f };
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, heightAlpha, heightUnit));
		RunEditPasses();
		const auto nodeOf = [&](uint32_t sx, uint32_t sz)
		{
			for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
				if (base.nodes.nodes[n].lod == 0 && base.nodes.nodes[n].gridX == static_cast<int32_t>(sx) && base.nodes.nodes[n].gridZ == static_cast<int32_t>(sz)) return n;
			return SIZE_MAX;
		};

		TerrainBrushParams params{};
		params.heightAlpha = heightAlpha;
		params.heightUnit = heightUnit;
		params.radius = 9.5f;
		params.hardness = 0.35f;
		// 1) 起伏を作る: 共有列(x = 128)をまたぐ細い尾根(小半径の Raise)。
		std::vector<TerrainBrushStamp> ridge{};
		for (int i = 0; i < 16; ++i) ridge.push_back(TerrainBrushStamp{ 120.0f + i * 1.0f, 118.0f + i * 0.6f, 1.0f });
		params.mode = TerrainBrushMode::Raise;
		params.radius = 2.5f;
		params.strength = 1.5f;
		_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ ridge.data(), ridge.size() }, Vector3f{ 0.0f, 0.0f, 0.0f });
		RunEditPasses();

		std::vector<TerrainBrushStamp> stamps{};
		for (int i = 0; i < 12; ++i) stamps.push_back(TerrainBrushStamp{ 118.0f + i * 1.7f, 120.0f + i * 0.9f, 0.5f + 0.04f * i });
		const TerrainBrushMode modes[]{ TerrainBrushMode::Smooth, TerrainBrushMode::Erase };
		for (const TerrainBrushMode mode : modes)
		{
			// 入力(GPU の現状態)を読む。
			std::vector<std::vector<int16_t>> delta(static_cast<size_t>(kSectorsX) * kSectorsZ);
			std::vector<std::vector<float>> composed(static_cast<size_t>(kSectorsX) * kSectorsZ);
			for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
				for (uint32_t sx = 0; sx < kSectorsX; ++sx)
				{
					ASSERT_TRUE(_session->ReadbackDelta(sx, sz, delta[sz * kSectorsX + sx]));
					ASSERT_TRUE(_session->ReadbackComposed(sx, sz, composed[sz * kSectorsX + sx]));
				}
			params.mode = mode;
			params.radius = 9.5f;
			params.strength = mode == TerrainBrushMode::Smooth ? 0.6f : 1.0f;
			_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, Vector3f{ 0.0f, 0.0f, 0.0f });
			RunEditPasses();
			size_t mismatch{ 0 }, changed{ 0 };
			for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
				for (uint32_t sx = 0; sx < kSectorsX; ++sx)
				{
					const float ox{ sx * kSectorSize }, oz{ sz * kSectorSize };
					bool overlaps{ false };
					for (const TerrainBrushStamp& st : stamps)
						overlaps |= st.x + params.radius >= ox && st.x - params.radius <= ox + kSectorSize
							&& st.z + params.radius >= oz && st.z - params.radius <= oz + kSectorSize;
					std::vector<int16_t> cpu{ delta[sz * kSectorsX + sx] };
					if (overlaps)
					{
						const float* neighborhood[9]{};
						for (int32_t dz = -1; dz <= 1; ++dz)
							for (int32_t dx = -1; dx <= 1; ++dx)
							{
								const int32_t nx{ static_cast<int32_t>(sx) + dx }, nz{ static_cast<int32_t>(sz) + dz };
								if (nx >= 0 && nz >= 0 && nx < static_cast<int32_t>(kSectorsX) && nz < static_cast<int32_t>(kSectorsZ))
									neighborhood[(dz + 1) * 3 + (dx + 1)] = composed[static_cast<size_t>(nz) * kSectorsX + static_cast<size_t>(nx)].data();
							}
						ApplyTerrainBrushToSector(params, Span<const TerrainBrushStamp>{ stamps.data(), stamps.size() }, ox, oz, kSpacing,
							base.nodes.nodeHeights[nodeOf(sx, sz)].data(), cpu.data(), neighborhood);
					}
					std::vector<int16_t> gpu{};
					ASSERT_TRUE(_session->ReadbackDelta(sx, sz, gpu));
					for (size_t i = 0; i < gpu.size(); ++i)
					{
						EXPECT_LE(std::abs(static_cast<int>(gpu[i]) - static_cast<int>(cpu[i])), 1) << "mode " << static_cast<int>(mode) << " sector " << sx << "," << sz << " texel " << i;
						mismatch += gpu[i] != cpu[i];
						changed += gpu[i] != delta[sz * kSectorsX + sx][i];
					}
				}
			std::printf("[terrain-brush] mode=%d changed=%zu mismatches=%zu\n", static_cast<int>(mode), changed, mismatch);
			EXPECT_GT(changed, 100u);
			EXPECT_LE(mismatch, changed / 1000u + 1u);
		}

		// 強さ 1・筆圧 1 の Erase: 内側(重み 1)の差分は 1 スタンプで 0 に戻る(0 方向の切り捨て = ±1 が残らない)。
		// 中心 (118, 120) = セクタ (0,0)。(上の Erase は筆圧 < 1 なので割合でしか減らない = 仕様)
		params.mode = TerrainBrushMode::Erase;
		params.strength = 1.0f;
		const TerrainBrushStamp full{ 118.0f, 120.0f, 1.0f };
		_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ &full, 1 }, Vector3f{ 0.0f, 0.0f, 0.0f });
		RunEditPasses();
		std::vector<int16_t> erased{};
		ASSERT_TRUE(_session->ReadbackDelta(0, 0, erased));
		const uint32_t ci{ static_cast<uint32_t>(118.0f / kSpacing) }, cj{ static_cast<uint32_t>(120.0f / kSpacing) };
		EXPECT_EQ(erased[static_cast<size_t>(cj) * kN + ci], 0);
		_session->End();
	}

	// Smooth は起伏を減らす(尾根の高低差が縮む)。
	TEST_F(TerrainEditGpuTest, SmoothReducesRidgeRelief)
	{
		const std::vector<float> baseField(static_cast<size_t>(kW) * kH, 10.0f); // 平面
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		std::vector<float> lod0{};
		for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
		{
			if (base.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), base.nodes.nodeHeights[n].begin(), base.nodes.nodeHeights[n].end());
		}
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, 1.0f, 0.01f));
		RunEditPasses();
		TerrainBrushParams params{};
		params.mode = TerrainBrushMode::Raise;
		params.radius = 1.5f;
		params.hardness = 0.5f;
		params.strength = 2.0f;
		const TerrainBrushStamp spike{ 64.0f, 64.0f, 1.0f };
		_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ &spike, 1 }, Vector3f{ 0.0f, 0.0f, 0.0f });
		RunEditPasses();
		std::vector<float> before{};
		ASSERT_TRUE(_session->ReadbackComposed(0, 0, before));
		const size_t center{ static_cast<size_t>(64.0f / kSpacing) * kN + static_cast<size_t>(64.0f / kSpacing) };
		const float reliefBefore{ before[center] - 10.0f };
		params.mode = TerrainBrushMode::Smooth;
		params.radius = 6.0f;
		params.strength = 1.0f;
		for (int i = 0; i < 4; ++i)
		{
			_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ &spike, 1 }, Vector3f{ 0.0f, 0.0f, 0.0f });
			RunEditPasses();
		}
		std::vector<float> after{};
		ASSERT_TRUE(_session->ReadbackComposed(0, 0, after));
		const float reliefAfter{ after[center] - 10.0f };
		std::printf("[terrain-brush] smooth relief %.3f -> %.3f m\n", reliefBefore, reliefAfter);
		EXPECT_GT(reliefBefore, 1.0f);
		EXPECT_LT(reliefAfter, reliefBefore * 0.5f);
		_session->End();
	}

	// ドラッグ中のカーソル追従用の非同期読み戻し(RequestComposedReadbackAsync / Collect / Discard)。
	// 結果は同期の ReadbackComposed とビット一致・同じセクタは同時に 1 本・捨てた要求は出てこない・
	// 未完了のまま End してもバッファを漏らさない(検証層のエラーなし)。
	TEST_F(TerrainEditGpuTest, AsyncComposedReadbackMatchesSyncAndHonorsDiscard)
	{
		const std::vector<float> baseField(static_cast<size_t>(kW) * kH, 10.0f);
		CpuReference base{};
		base.Build(baseField);
		CreateResource(base);
		std::vector<float> lod0{};
		for (size_t n = 0; n < base.nodes.nodes.size(); ++n)
		{
			if (base.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), base.nodes.nodeHeights[n].begin(), base.nodes.nodeHeights[n].end());
		}
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, 1.0f, 0.01f));
		EXPECT_FALSE(_session->RequestComposedReadbackAsync(0, 0)); // 合成前は出さない(composed が未初期化)
		RunEditPasses();
		TerrainBrushParams params{};
		params.mode = TerrainBrushMode::Raise;
		params.radius = 4.0f;
		params.hardness = 0.5f;
		params.strength = 1.5f;
		const TerrainBrushStamp stamp{ 64.0f, 64.0f, 1.0f };
		_session->ApplyStroke(params, Span<const TerrainBrushStamp>{ &stamp, 1 }, Vector3f{ 0.0f, 0.0f, 0.0f });
		RunEditPasses();

		ASSERT_TRUE(_session->RequestComposedReadbackAsync(0, 0));
		EXPECT_FALSE(_session->RequestComposedReadbackAsync(0, 0)); // 未完了の間は 2 本目を出さない
		_device->WaitIdle();
		std::vector<TerrainComposedReadback> results{};
		_session->CollectComposedReadbacks(results);
		ASSERT_EQ(results.size(), 1u);
		EXPECT_EQ(results[0].sectorX, 0u);
		EXPECT_EQ(results[0].sectorZ, 0u);
		std::vector<float> sync{};
		ASSERT_TRUE(_session->ReadbackComposed(0, 0, sync));
		ASSERT_EQ(results[0].heights.size(), sync.size());
		EXPECT_EQ(std::memcmp(results[0].heights.data(), sync.data(), sync.size() * sizeof(float)), 0);
		const size_t center{ static_cast<size_t>(64.0f / kSpacing) * kN + static_cast<size_t>(64.0f / kSpacing) };
		EXPECT_GT(results[0].heights[center], 10.5f); // 盛った後の高さ(読み戻しがストロークの後に走った)
		EXPECT_EQ(_session->PendingComposedReadbacks(), 0u);

		// 捨てた要求は結果を出さない(バッファは完了後に解放)。捨てた後は同じセクタを出し直せる。
		ASSERT_TRUE(_session->RequestComposedReadbackAsync(0, 0));
		_session->DiscardComposedReadbacks();
		ASSERT_TRUE(_session->RequestComposedReadbackAsync(0, 0));
		_device->WaitIdle();
		results.clear();
		_session->CollectComposedReadbacks(results);
		EXPECT_EQ(results.size(), 1u);
		EXPECT_EQ(_session->PendingComposedReadbacks(), 0u);

		// 未完了のまま End(DestroySectors が待ってから解放する)。
		ASSERT_TRUE(_session->RequestComposedReadbackAsync(1, 0));
		_session->End();
		EXPECT_EQ(_session->PendingComposedReadbacks(), 0u);
	}

	// セッション外の層の変化を base 補正で追従させる(ProceduralLandscape.md §8.2 (e))。
	// cooked = base + A_old + B。セッションは B に束縛(initial = B)。A が A_new に変わったら α_A·u_A·(A_new − A_old) を
	// AdjustBase で足す → 合成 == cook(base + A_new + B)。加算順が cook と違うので float の差は ulp 程度を許容する。
	TEST_F(TerrainEditGpuTest, BaseAdjustForOtherLayerMatchesCookCompose)
	{
		const std::vector<float> baseField{ MakeField() };
		std::mt19937 rng{ 4242u };
		std::uniform_int_distribution<int32_t> dv{ -500, 500 };
		std::vector<int16_t> aOld(baseField.size()), aNew(baseField.size()), b(baseField.size());
		for (size_t i = 0; i < baseField.size(); ++i)
		{
			aOld[i] = static_cast<int16_t>(dv(rng));
			aNew[i] = static_cast<int16_t>(dv(rng));
			b[i] = static_cast<int16_t>(dv(rng));
		}
		const float alphaA{ 0.5f }, unitA{ 0.02f }, alphaB{ 1.0f }, unitB{ 0.01f };
		const auto compose = [&](const std::vector<int16_t>& a)
		{
			TerrainEditLayerInput layers[2]{};
			layers[0].heightAlpha = alphaA; layers[0].heightUnit = unitA; layers[0].heightDelta = a.data();
			layers[1].heightAlpha = alphaB; layers[1].heightUnit = unitB; layers[1].heightDelta = b.data();
			std::vector<float> out(baseField.size());
			ComposeTerrainEditLayers(baseField.data(), nullptr, kW, kH, Span<const TerrainEditLayerInput>{ layers, 2 }, out.data(), nullptr);
			return out;
		};
		const std::vector<float> cookedOld{ compose(aOld) };
		const std::vector<float> cookedNew{ compose(aNew) };
		CpuReference cooked{};
		cooked.Build(cookedOld);
		CreateResource(cooked);
		std::vector<float> lod0{};
		for (size_t n = 0; n < cooked.nodes.nodes.size(); ++n)
		{
			if (cooked.nodes.nodes[n].lod != 0) continue;
			lod0.insert(lod0.end(), cooked.nodes.nodeHeights[n].begin(), cooked.nodes.nodeHeights[n].end());
		}
		ASSERT_TRUE(_session->Begin(*_resource, Span<const float>{ lod0.data(), lod0.size() }, alphaB, unitB));
		const auto slice = [&](const auto& field, uint32_t sx, uint32_t sz, auto value)
		{
			std::vector<decltype(value)> out(kN * kN);
			for (uint32_t j = 0; j < kN; ++j)
				for (uint32_t i = 0; i < kN; ++i)
					out[j * kN + i] = static_cast<decltype(value)>(field[(sz * kTerrainQuadsPerNode + j) * kW + sx * kTerrainQuadsPerNode + i]);
			return out;
		};
		for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
			for (uint32_t sx = 0; sx < kSectorsX; ++sx)
			{
				const std::vector<int16_t> initial{ slice(b, sx, sz, int16_t{}) };
				_session->SetInitialDelta(sx, sz, Span<const int16_t>{ initial.data(), initial.size() });
			}
		RunEditPasses();

		// A の変化を base へ(セクタごと)。
		for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
			for (uint32_t sx = 0; sx < kSectorsX; ++sx)
			{
				std::vector<float> offsets(kN * kN);
				const std::vector<int16_t> before{ slice(aOld, sx, sz, int16_t{}) };
				const std::vector<int16_t> after{ slice(aNew, sx, sz, int16_t{}) };
				for (size_t i = 0; i < offsets.size(); ++i)
				{
					offsets[i] = alphaA * unitA * static_cast<float>(after[i] - before[i]);
				}
				_session->AdjustBase(sx, sz, Span<const float>{ offsets.data(), offsets.size() });
			}
		EXPECT_EQ(_session->TouchedSectors().size(), static_cast<size_t>(kSectorsX) * kSectorsZ); // 物理も追従させる対象
		RunEditPasses();

		float maxDiff{ 0.0f };
		for (uint32_t sz = 0; sz < kSectorsZ; ++sz)
			for (uint32_t sx = 0; sx < kSectorsX; ++sx)
			{
				std::vector<float> composed{};
				ASSERT_TRUE(_session->ReadbackComposed(sx, sz, composed));
				const std::vector<float> expected{ slice(cookedNew, sx, sz, float{}) };
				for (size_t i = 0; i < composed.size(); ++i)
				{
					maxDiff = (std::max)(maxDiff, std::abs(composed[i] - expected[i]));
				}
			}
		std::printf("[terrain-edit] base adjust: max |composed - cook| = %.3g m\n", maxDiff);
		EXPECT_LT(maxDiff, 1.0e-4f);

		// initial の再適用で補正が消えない(二重にも引かれない)。
		const std::vector<int16_t> initial00{ slice(b, 0, 0, int16_t{}) };
		_session->SetInitialDelta(0, 0, Span<const int16_t>{ initial00.data(), initial00.size() });
		RunEditPasses();
		std::vector<float> again{};
		ASSERT_TRUE(_session->ReadbackComposed(0, 0, again));
		const std::vector<float> expected00{ slice(cookedNew, 0, 0, float{}) };
		float maxAgain{ 0.0f };
		for (size_t i = 0; i < again.size(); ++i) maxAgain = (std::max)(maxAgain, std::abs(again[i] - expected00[i]));
		EXPECT_LT(maxAgain, 1.0e-4f);
		_session->End();
	}
}
