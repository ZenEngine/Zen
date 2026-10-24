#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/TerrainWorldDataProbe.CsTerrainWorldDataProbe.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

// 地形 WorldData の GPU サンプラ(ZnShaders.Terrain.WorldData)が CPU 参照(同じノード探索・同じ双一次)と一致する
// ことを固定する(ProceduralLandscape.md §4 L0「共通サンプラ」)。ノード index の算術(粗→細・LOD 内 z 優先)、
// 2 冪で割り切れないセクタ数、ノード境界の共有サンプル、範囲外の棄却を含む。
namespace
{
	using namespace zen;
	using namespace zen::generated::targets::windows_dx12;

	constexpr uint32_t kN{ kTerrainRenderSamplesPerNode };
	constexpr uint32_t kQ{ kTerrainRenderQuadsPerNode };
	constexpr uint32_t kSectorsX{ 3 };
	constexpr uint32_t kSectorsZ{ 2 };
	constexpr uint32_t kLodCount{ 3 }; // LOD2: 1×1 / LOD1: 2×1 / LOD0: 3×2 = 9 ノード
	constexpr float kSpacing{ 0.5f };
	constexpr float kSectorSize{ kSpacing * kQ };
	constexpr float kOriginX{ -40.0f };
	constexpr float kOriginZ{ 12.5f };

	uint32_t GridW(uint32_t lod) { return (kSectorsX + (1u << lod) - 1u) >> lod; }
	uint32_t GridH(uint32_t lod) { return (kSectorsZ + (1u << lod) - 1u) >> lod; }

	/** 合成ノード群(値は index の決定的な関数。層ごとに違うパターン)。 */
	struct SyntheticTerrain final
	{
		struct Node final
		{
			uint32_t lod{}, gx{}, gz{};
			std::vector<uint16_t> heights{};
			std::vector<uint8_t> materials{}, slope{}, curvature{};
		};
		std::vector<Node> nodes{};
		std::vector<TerrainNodeDesc> descs{};
		TerrainRenderView view{};

		static uint16_t HeightAt(uint32_t lod, uint32_t gx, uint32_t gz, uint32_t i, uint32_t j)
		{
			// 全体格子座標に対する関数(= 隣ノードと共有サンプルで一致する)。
			const uint32_t stride{ 1u << lod };
			const uint32_t col{ gx * kQ * stride + i * stride };
			const uint32_t row{ gz * kQ * stride + j * stride };
			return static_cast<uint16_t>((col * 37u + row * 91u + (col * row) % 13u) & 0xFFFFu);
		}
		static uint8_t LayerAt(uint32_t layer, uint32_t lod, uint32_t gx, uint32_t gz, uint32_t i, uint32_t j)
		{
			const uint32_t stride{ 1u << lod };
			const uint32_t col{ gx * kQ * stride + i * stride };
			const uint32_t row{ gz * kQ * stride + j * stride };
			return static_cast<uint8_t>((col * (3u + layer) + row * (5u + 2u * layer) + layer * 17u) & 0xFFu);
		}

		void Build()
		{
			nodes.clear();
			descs.clear();
			for (uint32_t lodPlus = kLodCount; lodPlus > 0; --lodPlus)
			{
				const uint32_t lod{ lodPlus - 1 };
				for (uint32_t gz = 0; gz < GridH(lod); ++gz)
					for (uint32_t gx = 0; gx < GridW(lod); ++gx)
					{
						Node node{};
						node.lod = lod; node.gx = gx; node.gz = gz;
						node.heights.resize(static_cast<size_t>(kN) * kN);
						node.materials.resize(node.heights.size());
						node.slope.resize(node.heights.size());
						node.curvature.resize(node.heights.size());
						for (uint32_t j = 0; j < kN; ++j)
							for (uint32_t i = 0; i < kN; ++i)
							{
								const size_t k{ static_cast<size_t>(j) * kN + i };
								node.heights[k] = HeightAt(lod, gx, gz, i, j);
								node.slope[k] = LayerAt(1, lod, gx, gz, i, j);
								node.curvature[k] = LayerAt(2, lod, gx, gz, i, j);
								node.materials[k] = LayerAt(3, lod, gx, gz, i, j);
							}
						nodes.push_back(std::move(node));
					}
			}
			// childBase: 子 (2x, 2z) の index(採番順に連続)。
			descs.resize(nodes.size());
			for (size_t n = 0; n < nodes.size(); ++n)
			{
				const Node& node{ nodes[n] };
				TerrainNodeDesc& d{ descs[n] };
				d.lod = node.lod; d.gridX = static_cast<int32_t>(node.gx); d.gridZ = static_cast<int32_t>(node.gz);
				d.minHeight = 0.0f; d.maxHeight = 1.0f;
				d.heights = Span<const uint16_t>{ node.heights.data(), node.heights.size() };
				d.materialIds = Span<const uint8_t>{ node.materials.data(), node.materials.size() };
				d.slope = Span<const uint8_t>{ node.slope.data(), node.slope.size() };
				d.curvature = Span<const uint8_t>{ node.curvature.data(), node.curvature.size() };
				if (node.lod > 0)
				{
					for (size_t c = 0; c < nodes.size(); ++c)
					{
						if (nodes[c].lod == node.lod - 1 && nodes[c].gx == node.gx * 2 && nodes[c].gz == node.gz * 2)
						{
							d.childBase = static_cast<uint32_t>(c);
							break;
						}
					}
				}
			}
			view = TerrainRenderView{};
			view.originX = kOriginX; view.originY = 0.0f; view.originZ = kOriginZ;
			view.sampleSpacing = kSpacing;
			view.heightOffset = 3.0f; view.heightScale = 50.0f;
			view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
			view.lodCount = kLodCount; view.rootCount = 1;
			view.nodes = Span<const TerrainNodeDesc>{ descs.data(), descs.size() };
		}

		/** CPU 参照(ZnShaders.Terrain.WorldData と同じ規則)。slot: 0 高さ / 1 傾斜 / 2 曲率 / 3 ID。 */
		bool Sample(uint32_t slot, float x, float z, uint32_t lod, float& outValue) const
		{
			outValue = 0.0f;
			if (lod >= kLodCount) return false;
			const float nodeSize{ kSectorSize * static_cast<float>(1u << lod) };
			const float lx{ x - kOriginX }, lz{ z - kOriginZ };
			if (lx < 0.0f || lz < 0.0f || lx > kSectorsX * kSectorSize || lz > kSectorsZ * kSectorSize) return false;
			const uint32_t gx{ (std::min)(static_cast<uint32_t>(lx / nodeSize), GridW(lod) - 1u) };
			const uint32_t gz{ (std::min)(static_cast<uint32_t>(lz / nodeSize), GridH(lod) - 1u) };
			const float texelSize{ kSpacing * static_cast<float>(1u << lod) };
			const float tx{ std::clamp((lx - gx * nodeSize) / texelSize, 0.0f, static_cast<float>(kQ)) };
			const float tz{ std::clamp((lz - gz * nodeSize) / texelSize, 0.0f, static_cast<float>(kQ)) };
			size_t index{ SIZE_MAX };
			for (size_t n = 0; n < nodes.size(); ++n)
				if (nodes[n].lod == lod && nodes[n].gx == gx && nodes[n].gz == gz) { index = n; break; }
			if (index == SIZE_MAX) return false;
			const Node& node{ nodes[index] };
			const uint32_t i0{ (std::min)(static_cast<uint32_t>(tx), kQ - 1u) };
			const uint32_t j0{ (std::min)(static_cast<uint32_t>(tz), kQ - 1u) };
			const float fx{ std::clamp(tx - static_cast<float>(i0), 0.0f, 1.0f) };
			const float fz{ std::clamp(tz - static_cast<float>(j0), 0.0f, 1.0f) };
			const auto load{ [&](uint32_t i, uint32_t j) -> float {
				const size_t k{ static_cast<size_t>(j) * kN + i };
				switch (slot)
				{
				case 0: return node.heights[k] / 65535.0f;
				case 1: return node.slope[k] / 255.0f;
				case 2: return node.curvature[k] / 255.0f;
				default: return node.materials[k] / 255.0f;
				}
			} };
			const float a{ load(i0, j0) }, b{ load(i0 + 1, j0) }, c{ load(i0, j0 + 1) }, d{ load(i0 + 1, j0 + 1) };
			const float top{ a + (b - a) * fx };
			const float bottom{ c + (d - c) * fx };
			outValue = top + (bottom - top) * fz;
			return true;
		}

		/** 算術のノード index(GPU TerrainWorldDataNodeIndex と同じ)。 */
		static uint32_t NodeIndex(uint32_t lod, uint32_t gx, uint32_t gz)
		{
			uint32_t base{ 0 };
			for (uint32_t l = kLodCount; l > lod + 1u; --l) base += GridW(l - 1) * GridH(l - 1);
			return base + gz * GridW(lod) + gx;
		}
	};

	class TerrainWorldDataGpuTest : public ::testing::Test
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
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = _shaders->GetBytecode("Passes.TerrainWorldDataProbe", "CsTerrainWorldDataProbe");
			desc.debugName = u8"TerrainWorldDataProbe";
			_pipeline = _psoCache->GetOrCreate(desc);
		}

		void TearDown() override
		{
			if (!_device) return;
			_device->WaitIdle();
			if (_resource) { _resource->Destroy(*_device); _resource.reset(); }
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

		struct Probe final { float x, z, lod, slot; };
		struct Result final { float value; uint32_t ok; };

		std::vector<Result> RunProbes(const TerrainWorldDataGpu& worldData, const std::vector<Probe>& probes)
		{
			const uint64_t probeBytes{ probes.size() * sizeof(Probe) };
			const uint64_t resultBytes{ probes.size() * sizeof(Result) };
			const rhi::BufferHandle probeBuffer{ _device->CreateBuffer({ .sizeInBytes = probeBytes,
				.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"WorldDataProbes" }) };
			std::memcpy(_device->GetMappedAddress(probeBuffer), probes.data(), static_cast<size_t>(probeBytes));
			const rhi::BufferDesc resultDesc{ .sizeInBytes = resultBytes,
				.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"WorldDataProbeResults" };
			const rhi::BufferHandle resultBuffer{ _device->CreateBuffer(resultDesc) };
			const rhi::BufferDesc readbackDesc{ .sizeInBytes = resultBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"WorldDataProbeReadback" };
			const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };

			gProbeCB constants{};
			constants.probeSrv = _device->GetSrvIndex(probeBuffer);
			constants.probeCount = static_cast<uint32_t>(probes.size());
			constants.worldDataTableSrv = worldData.tableSrv;
			constants.worldDataSectorsX = worldData.sectorsX;
			constants.worldDataSectorsZ = worldData.sectorsZ;
			constants.worldDataLodCount = worldData.lodCount;
			constants.worldDataOriginX = worldData.originX;
			constants.worldDataOriginZ = worldData.originZ;
			constants.worldDataSectorSize = worldData.sectorSizeMeters;
			constants.worldDataSpacing = worldData.sampleSpacing;
			constants.worldDataHeightOffset = worldData.heightOffset;
			constants.worldDataHeightScale = worldData.heightScale;
			constants.worldDataNodeCount = worldData.nodeCount;

			RenderGraph graph{ *_device, *_pool };
			const RGBufferHandle result{ graph.ImportBuffer(u8"WorldDataProbeResults", resultBuffer, resultDesc,
				rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"WorldDataProbeReadback", readback, readbackDesc,
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct ProbeData final { RGBufferWriteAccess result{}; };
			rhi::Device* const device{ _device.get() };
			const rhi::PipelineHandle pipeline{ _pipeline };
			const uint32_t groups{ (static_cast<uint32_t>(probes.size()) + 63u) / 64u };
			(void)graph.AddComputePass<ProbeData>(u8"TerrainWorldDataProbe",
				[&](ComputePassBuilder& builder, ProbeData& data)
				{
					data.result = builder.Write(result, rhi::PipelineAccess::UavCompute);
				},
				[device, pipeline, constants, groups](const RenderGraphRegistry& registry, const ProbeData& data, rhi::CommandContext& ctx) mutable
				{
					constants.resultUav = registry.GetUavIndex(data.result);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(groups, 1, 1);
				});
			struct CopyData final { RGBufferReadAccess src{}; };
			(void)graph.AddComputePass<CopyData>(u8"TerrainWorldDataProbeReadback",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.src = builder.Read(result, rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, resultBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.src), 0, resultBytes);
				});
			graph.Compile();
			const rhi::SyncPoint sync{ graph.Execute() };
			_device->WaitCpu(sync);
			std::vector<Result> results(probes.size());
			std::memcpy(results.data(), _device->GetMappedAddress(readback), static_cast<size_t>(resultBytes));
			_device->DestroyBuffer(readback);
			_device->DestroyBuffer(resultBuffer);
			_device->DestroyBuffer(probeBuffer);
			return results;
		}

		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<RenderGraphResourcePool> _pool{};
		std::unique_ptr<ShaderLibrary> _shaders{};
		std::unique_ptr<PsoCache> _psoCache{};
		std::unique_ptr<GpuUploadManager> _uploads{};
		std::unique_ptr<MaterialSystem> _materials{};
		std::unique_ptr<TerrainRenderResource> _resource{};
		rhi::PipelineHandle _pipeline{};
		SyntheticTerrain _terrain{};
	};

	/**
	* 高さ + 法線(中央差分)は、隣が地形の外なら中心の高さで代用する(WorldData.slang)。地形の縁・角で CPU 参照と一致すること。
	* 代用を 0m にすると(読めなかった隣の高さを使うと)縁の法線が大きく倒れて落ちる。
	*/
	TEST_F(TerrainWorldDataGpuTest, HeightNormalAtTerrainEdgeUsesCenterForMissingNeighbors)
	{
		_terrain.Build();
		_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, _terrain.view);
		ASSERT_NE(_resource, nullptr);
		_uploads->Flush();
		const TerrainWorldDataGpu& wd{ _resource->WorldData() };
		ASSERT_TRUE(wd.IsValid());

		const float maxX{ kOriginX + kSectorsX * kSectorSize };
		const float maxZ{ kOriginZ + kSectorsZ * kSectorSize };
		const float points[][2]{
			{ kOriginX, kOriginZ + 3.0f }, { maxX, kOriginZ + 3.0f },       // 左右の縁
			{ kOriginX + 3.0f, kOriginZ }, { kOriginX + 3.0f, maxZ },       // 前後の縁
			{ kOriginX, kOriginZ }, { maxX, maxZ },                         // 角
			{ kOriginX + 7.25f, kOriginZ + 5.5f },                          // 内側(代用なし)
		};
		std::vector<Probe> probes{};
		for (const auto& point : points)
		{
			probes.push_back(Probe{ point[0], point[1], 0.0f, 1000.0f }); // TerrainWorldDataProbe.slang kProbeSlotNormalX
			probes.push_back(Probe{ point[0], point[1], 0.0f, 1001.0f }); // kProbeSlotNormalZ
		}
		const std::vector<Result> results{ RunProbes(wd, probes) };
		ASSERT_EQ(results.size(), probes.size());

		const float heightOffset{ 3.0f };
		const float heightScale{ 50.0f };
		const auto heightOr = [&](const float x, const float z, const float fallback)
		{
			float v{ 0.0f };
			return _terrain.Sample(0u, x, z, 0u, v) ? heightOffset + v * heightScale : fallback;
		};
		for (size_t p = 0; p < std::size(points); ++p)
		{
			const float x{ points[p][0] };
			const float z{ points[p][1] };
			const float center{ heightOr(x, z, 0.0f) };
			const float d{ kSpacing };
			const float nx{ (heightOr(x - d, z, center) - heightOr(x + d, z, center)) / (2.0f * d) };
			const float nz{ (heightOr(x, z - d, center) - heightOr(x, z + d, center)) / (2.0f * d) };
			const float ny{ 1.0f / std::sqrt(nx * nx + 1.0f + nz * nz) };
			ASSERT_NE(results[p * 2].ok, 0u) << "point " << p;
			EXPECT_NEAR(results[p * 2].value, nx * ny, 1.0e-3f) << "法線 x point " << p << " (" << x << "," << z << ")";
			EXPECT_NEAR(results[p * 2 + 1].value, nz * ny, 1.0e-3f) << "法線 z point " << p << " (" << x << "," << z << ")";
		}
	}

	TEST_F(TerrainWorldDataGpuTest, SamplerMatchesCpuReferenceAcrossNodesAndLods)
	{
		_terrain.Build();
		ASSERT_EQ(_terrain.nodes.size(), 9u);
		// 採番規約の確認(粗→細・LOD 内 z 優先)= GPU の算術 index と同じ並びで resource に渡っている。
		for (size_t n = 0; n < _terrain.nodes.size(); ++n)
		{
			ASSERT_EQ(SyntheticTerrain::NodeIndex(_terrain.nodes[n].lod, _terrain.nodes[n].gx, _terrain.nodes[n].gz), n) << n;
		}
		_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, _terrain.view);
		ASSERT_NE(_resource, nullptr);
		_uploads->Flush();
		const TerrainWorldDataGpu& wd{ _resource->WorldData() };
		ASSERT_TRUE(wd.IsValid());
		EXPECT_EQ(wd.nodeCount, 9u);
		EXPECT_FLOAT_EQ(wd.heightOffset, 3.0f);

		std::vector<Probe> probes{};
		std::mt19937 rng{ 4242u };
		std::uniform_real_distribution<float> ux{ kOriginX - 10.0f, kOriginX + kSectorsX * kSectorSize + 10.0f };
		std::uniform_real_distribution<float> uz{ kOriginZ - 10.0f, kOriginZ + kSectorsZ * kSectorSize + 10.0f };
		for (int i = 0; i < 4000; ++i)
		{
			probes.push_back(Probe{ ux(rng), uz(rng), static_cast<float>(i % kLodCount), static_cast<float>((i / kLodCount) % 4) });
		}
		// ノード境界・格子点・地形の縁(共有サンプルと clamp)。
		for (uint32_t s = 0; s <= kSectorsX; ++s)
			for (uint32_t t = 0; t <= kSectorsZ; ++t)
				for (uint32_t lod = 0; lod < kLodCount; ++lod)
					for (uint32_t slot = 0; slot < 4; ++slot)
					{
						probes.push_back(Probe{ kOriginX + s * kSectorSize, kOriginZ + t * kSectorSize, static_cast<float>(lod), static_cast<float>(slot) });
						probes.push_back(Probe{ kOriginX + s * kSectorSize - 0.25f, kOriginZ + t * kSectorSize + 0.75f, static_cast<float>(lod), static_cast<float>(slot) });
					}
		probes.push_back(Probe{ kOriginX + 1.0f, kOriginZ + 1.0f, static_cast<float>(kLodCount), 0.0f }); // lod 範囲外 → ok=0

		const std::vector<Result> results{ RunProbes(wd, probes) };
		ASSERT_EQ(results.size(), probes.size());
		uint32_t inside{ 0 }, outside{ 0 };
		float maxErr{ 0.0f };
		for (size_t i = 0; i < probes.size(); ++i)
		{
			float expected{ 0.0f };
			const bool ok{ _terrain.Sample(static_cast<uint32_t>(probes[i].slot), probes[i].x, probes[i].z,
				static_cast<uint32_t>(probes[i].lod), expected) };
			ASSERT_EQ(results[i].ok != 0u, ok) << "probe " << i << " (" << probes[i].x << "," << probes[i].z << ") lod " << probes[i].lod << " slot " << probes[i].slot;
			if (!ok) { ++outside; continue; }
			++inside;
			const float err{ std::fabs(results[i].value - expected) };
			maxErr = (std::max)(maxErr, err);
			ASSERT_LT(err, 1.0e-5f) << "probe " << i << " (" << probes[i].x << "," << probes[i].z << ") lod " << probes[i].lod << " slot " << probes[i].slot
				<< " gpu=" << results[i].value << " cpu=" << expected;
		}
		EXPECT_GT(inside, 2000u);
		EXPECT_GT(outside, 200u);
		std::printf("[worlddata-gpu] probes=%zu inside=%u outside=%u maxErr=%.3e\n", probes.size(), inside, outside, maxErr);
	}

	TEST_F(TerrainWorldDataGpuTest, MissingLayersReportNotAvailable)
	{
		_terrain.Build();
		// Slope/Curvature/MaterialID を外した旧 cooked 相当: 高さは引けるが他スロットは ok=0。
		for (TerrainNodeDesc& d : _terrain.descs)
		{
			d.slope = {}; d.curvature = {}; d.materialIds = {};
		}
		_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, _terrain.view);
		ASSERT_NE(_resource, nullptr);
		_uploads->Flush();
		const std::vector<Probe> probes{
			Probe{ kOriginX + 5.0f, kOriginZ + 5.0f, 0.0f, 0.0f }, Probe{ kOriginX + 5.0f, kOriginZ + 5.0f, 0.0f, 1.0f },
			Probe{ kOriginX + 5.0f, kOriginZ + 5.0f, 1.0f, 2.0f }, Probe{ kOriginX + 5.0f, kOriginZ + 5.0f, 2.0f, 3.0f } };
		const std::vector<Result> results{ RunProbes(_resource->WorldData(), probes) };
		ASSERT_EQ(results.size(), 4u);
		EXPECT_EQ(results[0].ok, 1u);
		EXPECT_EQ(results[1].ok, 0u);
		EXPECT_EQ(results[2].ok, 0u);
		EXPECT_EQ(results[3].ok, 0u);
	}
}
