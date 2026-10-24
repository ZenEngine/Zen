#include <ZnRenderer/PlacementViabilityGpu.h>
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
#include <ZnPlacementCook/PlacementViability.h>
#include <ZnPlacementCook/PlacementGeometry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/PlacementViabilityProbe.CsPlacementViabilityProbe.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

// 配置 viability 式の GPU バックエンド(ZnShaders.Placement.Viability)が CPU 決定実装(EvaluatePlacementViability)と
// 一致することを固定する(ProceduralLandscape.md §5.3: 仕様上は許容差だが、両者とも Q16.16 整数演算なので厳密一致を要求する)。
// WorldData は CPU が地形全体の 1 枚の整数格子(PlacementWorldDataView)、GPU がノード別 257² テクスチャ(境界共有)を読む
// = 同じ全体格子から両方を作り、同じテクセルが取り出されることも同時に検証する。
namespace
{
	using namespace zen;
	using namespace zen::generated::targets::windows_dx12;

	constexpr uint32_t kN{ kTerrainRenderSamplesPerNode };
	constexpr uint32_t kQ{ kTerrainRenderQuadsPerNode };
	constexpr uint32_t kSectorsX{ 3 };
	constexpr uint32_t kSectorsZ{ 2 };
	constexpr uint32_t kLodCount{ 3 }; // LOD2: 1×1 / LOD1: 2×1 / LOD0: 3×2 = 9 ノード(配置は LOD0 だけ読む)
	constexpr float kSpacing{ 0.5f };  // 0.5 m 層 = texelsPerSector 256(セクタ 128 m)
	constexpr float kSectorSize{ kSpacing * kQ };
	constexpr uint32_t kFieldW{ kSectorsX * kQ + 1 };
	constexpr uint32_t kFieldH{ kSectorsZ * kQ + 1 };
	constexpr Fixed kHeightOffset{ FixedFromInt(3) };
	constexpr Fixed kHeightScale{ FixedFromInt(50) };

	uint32_t GridW(uint32_t lod) { return (kSectorsX + (1u << lod) - 1u) >> lod; }
	uint32_t GridH(uint32_t lod) { return (kSectorsZ + (1u << lod) - 1u) >> lod; }

	/** 全体整数格子(CPU の PlacementWorldDataView)と、それを切り出したノード群(GPU)。 */
	struct SyntheticTerrain final
	{
		std::vector<uint16_t> height{};
		std::vector<uint8_t> slope{}, curvature{}, material{};
		struct Node final
		{
			uint32_t lod{}, gx{}, gz{};
			std::vector<uint16_t> heights{};
			std::vector<uint8_t> materials{}, slope{}, curvature{};
		};
		std::vector<Node> nodes{};
		std::vector<TerrainNodeDesc> descs{};
		TerrainRenderView view{};

		void BuildField()
		{
			height.resize(static_cast<size_t>(kFieldW) * kFieldH);
			slope.resize(height.size());
			curvature.resize(height.size());
			material.resize(height.size());
			for (uint32_t row = 0; row < kFieldH; ++row)
				for (uint32_t col = 0; col < kFieldW; ++col)
				{
					const size_t k{ static_cast<size_t>(row) * kFieldW + col };
					// 高さ = 緩い斜面 + うねり(全範囲を使う)、傾斜 = 位置で変化、他はハッシュ風。
					height[k] = static_cast<uint16_t>((col * 61u + row * 97u + ((col / 16u) * (row / 16u)) % 251u) & 0xFFFFu);
					slope[k] = static_cast<uint8_t>(((col / 3u) + (row / 5u) + ((col * row) % 7u)) & 0xFFu);
					curvature[k] = static_cast<uint8_t>((col * 5u + row * 11u + 17u) & 0xFFu);
					material[k] = static_cast<uint8_t>((col * 7u + row * 13u + 51u) & 0xFFu);
				}
		}

		void BuildNodes()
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
						const uint32_t stride{ 1u << lod };
						for (uint32_t j = 0; j < kN; ++j)
							for (uint32_t i = 0; i < kN; ++i)
							{
								// 全体格子座標(粗い LOD は範囲外を clamp。配置は LOD0 しか読まない)。
								const uint32_t col{ (std::min)(gx * kQ * stride + i * stride, kFieldW - 1u) };
								const uint32_t row{ (std::min)(gz * kQ * stride + j * stride, kFieldH - 1u) };
								const size_t src{ static_cast<size_t>(row) * kFieldW + col };
								const size_t k{ static_cast<size_t>(j) * kN + i };
								node.heights[k] = height[src];
								node.slope[k] = slope[src];
								node.curvature[k] = curvature[src];
								node.materials[k] = material[src];
							}
						nodes.push_back(std::move(node));
					}
			}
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
			view.originX = -40.0f; view.originY = 0.0f; view.originZ = 12.5f;
			view.sampleSpacing = kSpacing;
			view.heightOffset = 3.0f; view.heightScale = 50.0f;
			view.sectorsX = kSectorsX; view.sectorsZ = kSectorsZ;
			view.lodCount = kLodCount; view.rootCount = 1;
			view.nodes = Span<const TerrainNodeDesc>{ descs.data(), descs.size() };
		}

		/** CPU 決定実装が読む WorldData(GPU と同じ全体格子)。 */
		PlacementWorldDataView MakeCpuView() const
		{
			PlacementWorldDataView v{};
			const auto set{ [&](PlacementWorldDataLayer layer, const void* data, uint8_t bytes) {
				PlacementWorldDataLayerView& l{ v.layers[static_cast<uint32_t>(layer)] };
				l.data = data; l.width = kFieldW; l.height = kFieldH; l.texelsPerSector = kQ; l.bytesPerTexel = bytes;
			} };
			set(PlacementWorldDataLayer::Height, height.data(), 2);
			set(PlacementWorldDataLayer::Slope, slope.data(), 1);
			set(PlacementWorldDataLayer::Curvature, curvature.data(), 1);
			set(PlacementWorldDataLayer::MaterialId, material.data(), 1);
			v.sectorsX = kSectorsX; v.sectorsZ = kSectorsZ;
			v.heightOffset = kHeightOffset; v.heightScale = kHeightScale;
			return v;
		}
	};

	PlacementInstr Instr(PlacementOpCode op, uint8_t dst, uint8_t a = 0, uint8_t b = 0, uint8_t c = 0, Fixed p0 = 0, Fixed p1 = 0, Fixed p2 = 0, Fixed p3 = 0)
	{
		PlacementInstr i{};
		i.op = op; i.dst = dst; i.a = a; i.b = b; i.c = c;
		i.p0 = p0; i.p1 = p1; i.p2 = p2; i.p3 = p3;
		return i;
	}
	PlacementInstr WorldDataInstr(uint8_t dst, PlacementWorldDataLayer layer)
	{
		PlacementInstr i{ Instr(PlacementOpCode::WorldData, dst) };
		i.layer = static_cast<uint8_t>(layer);
		return i;
	}
	constexpr Fixed F(double v) { return static_cast<Fixed>(v * 65536.0); }

	/** 全 opcode を通る手書きの式(値域を保つよう最後は Mul/Min で 0..1 に寄せる)。 */
	PlacementViabilityProgram BuildAllOpcodesProgram()
	{
		PlacementViabilityProgram p{};
		// 曲線: 高さ(m)→ 0..1 の山型(4 点)。
		p.curvePoints = { FixedFromInt(0), 0, FixedFromInt(15), F(0.4), FixedFromInt(30), kFixedOne, FixedFromInt(55), F(0.2) };
		using Op = PlacementOpCode;
		p.instrs.push_back(WorldDataInstr(0, PlacementWorldDataLayer::Slope));                      // r0 = slope 0..1
		p.instrs.push_back(WorldDataInstr(1, PlacementWorldDataLayer::Height));                     // r1 = height m
		p.instrs.push_back(Instr(Op::Noise, 2, 0, 0, 0, F(0.05), 7));                               // r2 = noise
		p.instrs.push_back(Instr(Op::ParentDistance, 3));                                          // r3
		p.instrs.push_back(Instr(Op::BiomeWeight, 4));                                             // r4
		p.instrs.push_back(Instr(Op::Const, 5, 0, 0, 0, F(0.5)));                                  // r5 = 0.5
		p.instrs.push_back(Instr(Op::Range, 6, 0, 0, 0, F(0.1), F(0.6), F(0.2)));                  // r6 = range(slope)
		p.instrs.push_back(Instr(Op::Curve, 7, 1, 0, 0, 0, 4));                                    // r7 = curve(height)
		p.instrs.push_back(Instr(Op::Mul, 8, 6, 7));                                               // r8
		p.instrs.push_back(Instr(Op::Add, 9, 8, 2));                                               // r9
		p.instrs.push_back(Instr(Op::Max, 10, 9, 5));                                              // r10
		p.instrs.push_back(Instr(Op::Min, 11, 10, 4));                                             // r11
		p.instrs.push_back(Instr(Op::Lerp, 12, 11, 2, 5));                                         // r12 = lerp(r11, noise, 0.5)
		p.instrs.push_back(Instr(Op::Remap, 13, 3, 0, 0, 0, FixedFromInt(50), kFixedOne, 0));      // r13 = remap(parentDist 0..50 → 1..0)
		p.instrs.push_back(Instr(Op::Invert, 14, 13));                                             // r14 = 1 − r13
		p.instrs.push_back(Instr(Op::Smoothstep, 15, 1, 0, 0, FixedFromInt(5), FixedFromInt(40))); // r15 = smoothstep(height 5..40)
		p.instrs.push_back(Instr(Op::Threshold, 0, 0, 0, 0, F(0.3)));                              // r0 = slope ≥ 0.3
		p.instrs.push_back(WorldDataInstr(1, PlacementWorldDataLayer::Curvature));                 // r1 = curvature
		p.instrs.push_back(WorldDataInstr(2, PlacementWorldDataLayer::MaterialId));                // r2 = material id
		p.instrs.push_back(WorldDataInstr(3, PlacementWorldDataLayer::Flow));                      // r3 = 0(未公開層)
		p.instrs.push_back(Instr(Op::Mul, 4, 12, 14));                                             // r4
		p.instrs.push_back(Instr(Op::Mul, 5, 4, 15));                                              // r5
		p.instrs.push_back(Instr(Op::Lerp, 6, 5, 1, 2));                                           // r6 = lerp(r5, curvature, material)
		p.instrs.push_back(Instr(Op::Add, 7, 6, 3));                                               // r7 = r6 + flow(0)
		p.instrs.push_back(Instr(Op::Mul, 8, 7, 0));                                               // r8 = r7 × threshold
		p.instrs.push_back(Instr(Op::Add, 9, 8, 6));                                               // r9 = r8 + r6(閾値 0 でも非零)
		p.instrs.push_back(Instr(Op::Output, 0, 9));
		return p;
	}

	class PlacementViabilityGpuTest : public ::testing::Test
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
			desc.computeShader = _shaders->GetBytecode("Passes.PlacementViabilityProbe", "CsPlacementViabilityProbe");
			desc.debugName = u8"PlacementViabilityProbe";
			_pipeline = _psoCache->GetOrCreate(desc);
			_terrain.BuildField();
			_terrain.BuildNodes();
			_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, _terrain.view);
			ASSERT_NE(_resource, nullptr);
			_uploads->Flush();
			ASSERT_TRUE(_resource->WorldData().IsValid());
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

		struct Probe final { Fixed x, z, parentDistance, biomeWeight; };

		rhi::BufferHandle MakeSrvBuffer(const void* data, uint64_t bytes, const char8_t* name)
		{
			const uint64_t size{ (std::max)(bytes, static_cast<uint64_t>(16)) };
			const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = size,
				.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = name }) };
			std::memset(_device->GetMappedAddress(buffer), 0, static_cast<size_t>(size));
			if (bytes != 0)
			{
				std::memcpy(_device->GetMappedAddress(buffer), data, static_cast<size_t>(bytes));
			}
			return buffer;
		}

		std::vector<uint32_t> RunProbes(const PlacementViabilityProgram& program, uint32_t noiseSeed, const std::vector<Probe>& probes)
		{
			const TerrainWorldDataGpu& worldData{ _resource->WorldData() };
			const std::vector<PlacementInstrGpu> packed{ PackPlacementProgram(program) };
			const rhi::BufferHandle probeBuffer{ MakeSrvBuffer(probes.data(), probes.size() * sizeof(Probe), u8"ViabilityProbes") };
			const rhi::BufferHandle instrBuffer{ MakeSrvBuffer(packed.data(), packed.size() * sizeof(PlacementInstrGpu), u8"ViabilityInstrs") };
			const rhi::BufferHandle curveBuffer{ MakeSrvBuffer(program.curvePoints.data(), program.curvePoints.size() * sizeof(Fixed), u8"ViabilityCurve") };
			const uint64_t resultBytes{ probes.size() * sizeof(uint32_t) };
			const rhi::BufferDesc resultDesc{ .sizeInBytes = resultBytes,
				.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"ViabilityProbeResults" };
			const rhi::BufferHandle resultBuffer{ _device->CreateBuffer(resultDesc) };
			const rhi::BufferDesc readbackDesc{ .sizeInBytes = resultBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ViabilityProbeReadback" };
			const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };

			gProbeCB constants{};
			constants.probeSrv = _device->GetSrvIndex(probeBuffer);
			constants.probeCount = static_cast<uint32_t>(probes.size());
			constants.noiseSeed = noiseSeed;
			constants.instrSrv = _device->GetSrvIndex(instrBuffer);
			constants.instrCount = static_cast<uint32_t>(packed.size());
			constants.curveSrv = _device->GetSrvIndex(curveBuffer);
			constants.curvePointCount = static_cast<uint32_t>(program.curvePoints.size());
			constants.heightOffsetFixed = kHeightOffset;
			constants.heightScaleFixed = kHeightScale;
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
			const RGBufferHandle result{ graph.ImportBuffer(u8"ViabilityProbeResults", resultBuffer, resultDesc,
				rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute) };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ViabilityProbeReadback", readback, readbackDesc,
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct ProbeData final { RGBufferWriteAccess result{}; };
			rhi::Device* const device{ _device.get() };
			const rhi::PipelineHandle pipeline{ _pipeline };
			const uint32_t groups{ (static_cast<uint32_t>(probes.size()) + 63u) / 64u };
			(void)graph.AddComputePass<ProbeData>(u8"PlacementViabilityProbe",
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
			(void)graph.AddComputePass<CopyData>(u8"PlacementViabilityProbeReadback",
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
			std::vector<uint32_t> results(probes.size());
			std::memcpy(results.data(), _device->GetMappedAddress(readback), static_cast<size_t>(resultBytes));
			_device->DestroyBuffer(readback);
			_device->DestroyBuffer(resultBuffer);
			_device->DestroyBuffer(curveBuffer);
			_device->DestroyBuffer(instrBuffer);
			_device->DestroyBuffer(probeBuffer);
			return results;
		}

		/** 地形内(+ 少しの外側 = clamp)にランダムなプローブ。 */
		std::vector<Probe> MakeProbes(uint32_t seed, size_t count) const
		{
			std::vector<Probe> probes{};
			std::mt19937 rng{ seed };
			const int32_t extentX{ static_cast<int32_t>(kSectorsX * kSectorSize * 65536.0f) };
			const int32_t extentZ{ static_cast<int32_t>(kSectorsZ * kSectorSize * 65536.0f) };
			std::uniform_int_distribution<int32_t> ux{ -FixedFromInt(4), extentX + FixedFromInt(4) };
			std::uniform_int_distribution<int32_t> uz{ -FixedFromInt(4), extentZ + FixedFromInt(4) };
			std::uniform_int_distribution<int32_t> ud{ 0, FixedFromInt(60) };
			std::uniform_int_distribution<int32_t> uw{ 0, kFixedOne };
			for (size_t i = 0; i < count; ++i)
			{
				probes.push_back(Probe{ ux(rng), uz(rng), ud(rng), uw(rng) });
			}
			// ノード境界・格子点(共有サンプル)と地形の縁。
			for (uint32_t s = 0; s <= kSectorsX; ++s)
				for (uint32_t t = 0; t <= kSectorsZ; ++t)
				{
					const Fixed x{ FixedFromInt(static_cast<int32_t>(s * kPlacementSectorMeters)) };
					const Fixed z{ FixedFromInt(static_cast<int32_t>(t * kPlacementSectorMeters)) };
					probes.push_back(Probe{ x, z, FixedFromInt(10), kFixedOne });
					probes.push_back(Probe{ x - F(0.25), z + F(0.75), FixedFromInt(25), F(0.5) });
					probes.push_back(Probe{ x + F(0.5), z - F(0.5), 0, F(0.25) });
				}
			return probes;
		}

		/** CPU 決定実装と突き合わせ(厳密一致)。 */
		void CompareWithCpu(const PlacementViabilityProgram& program, uint32_t noiseSeed, const std::vector<Probe>& probes, const char* label)
		{
			ASSERT_TRUE(ValidatePlacementViabilityProgram(program));
			const std::vector<uint32_t> gpu{ RunProbes(program, noiseSeed, probes) };
			ASSERT_EQ(gpu.size(), probes.size());
			const PlacementWorldDataView view{ _terrain.MakeCpuView() };
			uint32_t maxDiff{ 0 }, nonTrivial{ 0 };
			for (size_t i = 0; i < probes.size(); ++i)
			{
				PlacementViabilityContext ctx{};
				ctx.worldData = &view;
				ctx.x = probes[i].x;
				ctx.z = probes[i].z;
				ctx.parentDistance = probes[i].parentDistance;
				ctx.biomeWeight = probes[i].biomeWeight;
				ctx.noiseSeed = noiseSeed;
				const uint16_t cpu{ EvaluatePlacementViability(program, ctx) };
				const uint32_t diff{ cpu > gpu[i] ? cpu - gpu[i] : gpu[i] - cpu };
				maxDiff = (std::max)(maxDiff, diff);
				if (cpu != 0 && cpu != 65535) ++nonTrivial;
				ASSERT_EQ(gpu[i], static_cast<uint32_t>(cpu)) << label << " probe " << i << " x=" << probes[i].x << " z=" << probes[i].z
					<< " parentDistance=" << probes[i].parentDistance << " biomeWeight=" << probes[i].biomeWeight;
			}
			// 式が退化していない(0/65535 以外が十分にある)ことも確認(プリセットは Range が飽和するので 1/8 で十分)。
			EXPECT_GT(nonTrivial, probes.size() / 8) << label;
			std::printf("[viability-gpu] %s probes=%zu nonTrivial=%u maxDiff=%u\n", label, probes.size(), nonTrivial, maxDiff);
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

	TEST_F(PlacementViabilityGpuTest, PresetMatchesCpuExactly)
	{
		// 傾斜 10..40°(減衰 8°)× 高さ 10..45 m(減衰 6 m)。合成地形の値域(高さ 3..53 m・傾斜 0..90°)で境界をまたぐ。
		PlacementPresetParams params{};
		params.slopeMinDeg = FixedFromInt(10);
		params.slopeMaxDeg = FixedFromInt(40);
		params.slopeFalloffDeg = FixedFromInt(8);
		params.heightMin = FixedFromInt(10);
		params.heightMax = FixedFromInt(45);
		params.heightFalloff = FixedFromInt(6);
		const PlacementViabilityProgram program{ BuildPresetPlacementViability(params) };
		CompareWithCpu(program, 0x1234u, MakeProbes(4242u, 2000), "preset");
	}

	TEST_F(PlacementViabilityGpuTest, AllOpcodesMatchCpuExactly)
	{
		const PlacementViabilityProgram program{ BuildAllOpcodesProgram() };
		CompareWithCpu(program, 0xBEEFu, MakeProbes(777u, 2000), "all-opcodes");
	}

	TEST_F(PlacementViabilityGpuTest, WorldDataSamplerMatchesCpuBilinear)
	{
		// 各層を単独で出力(Height は m なので 0..1 に写してから)= GPU のノード切り出しが CPU の全体格子と同じテクセルを読む。
		const PlacementWorldDataLayer layers[]{ PlacementWorldDataLayer::Height, PlacementWorldDataLayer::Slope,
			PlacementWorldDataLayer::Curvature, PlacementWorldDataLayer::MaterialId };
		const std::vector<Probe> probes{ MakeProbes(99u, 1500) };
		for (const PlacementWorldDataLayer layer : layers)
		{
			PlacementViabilityProgram program{};
			program.instrs.push_back(WorldDataInstr(0, layer));
			if (layer == PlacementWorldDataLayer::Height)
			{
				program.instrs.push_back(Instr(PlacementOpCode::Remap, 0, 0, 0, 0, kHeightOffset, kHeightOffset + kHeightScale, 0, kFixedOne));
			}
			program.instrs.push_back(Instr(PlacementOpCode::Output, 0, 0));
			CompareWithCpu(program, 0u, probes, "worlddata");
		}
	}

	TEST_F(PlacementViabilityGpuTest, EmptyAndOutputlessPrograms)
	{
		const std::vector<Probe> probes{ Probe{ FixedFromInt(10), FixedFromInt(10), 0, kFixedOne }, Probe{ FixedFromInt(100), FixedFromInt(100), 0, 0 } };
		// 空 = 65535。
		{
			const PlacementViabilityProgram empty{};
			const std::vector<uint32_t> gpu{ RunProbes(empty, 0u, probes) };
			for (const uint32_t v : gpu) EXPECT_EQ(v, 65535u);
		}
		// Output 無し = 0(GPU も CPU と同じ規則)。
		{
			PlacementViabilityProgram noOutput{};
			noOutput.instrs.push_back(Instr(PlacementOpCode::Const, 0, 0, 0, 0, kFixedOne));
			const std::vector<uint32_t> gpu{ RunProbes(noOutput, 0u, probes) };
			for (const uint32_t v : gpu) EXPECT_EQ(v, 0u);
		}
	}

	TEST(PlacementViabilityGpuPack, LayoutMatchesInstruction)
	{
		PlacementInstr i{};
		i.op = PlacementOpCode::Remap; i.dst = 3; i.a = 5; i.b = 7; i.c = 9; i.layer = 11;
		i.p0 = -1; i.p1 = 2; i.p2 = 3; i.p3 = 4;
		const PlacementInstrGpu g{ PackPlacementInstr(i) };
		EXPECT_EQ(g.opDstAB, 12u | (3u << 8) | (5u << 16) | (7u << 24));
		EXPECT_EQ(g.cLayer, 9u | (11u << 8));
		EXPECT_EQ(g.p0, -1);
		EXPECT_EQ(g.p1, 2);
		EXPECT_EQ(g.p2, 3);
		EXPECT_EQ(g.p3, 4);
		const PlacementViabilityProgram program{ BuildPresetPlacementViability(PlacementPresetParams{}) };
		EXPECT_EQ(PackPlacementProgram(program).size(), program.instrs.size());
	}
}
