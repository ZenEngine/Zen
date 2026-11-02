#include "VisBufferSwRasterPass.h"
#include <ZnRenderer/PsoCache.h>
#include "MeshletCullPass.h"
#include "MeshletScene.h"
#include "VisBufferPass.h"  // VisBufferOutput / kVisBufferFormat
#include "../GBuffer/GBufferPass.h"    // kGBufferDepthFormat
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <Passes/VisBufferSwRaster.CsVisBufferSwRaster.g.h>
#include <Passes/VisBufferSwMaterialize.PsVisBufferSwMaterialize.g.h>

namespace zen
{
	namespace
	{
		using SwRasterConstants = generated::targets::windows_dx12::gSwRasterCB;
		using MaterializeConstants = generated::targets::windows_dx12::gMaterializeCB;
	}

	VisBufferSwRasterPass::VisBufferSwRasterPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeCompute = [&](const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.VisBufferSwRaster", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = makeCompute("CsVisBufferSwClear", u8"VisBufferSwClear");
		_tileInitPipeline = makeCompute("CsVisBufferSwTileInit", u8"VisBufferSwTileInit");
		_tileMarkPipeline = makeCompute("CsVisBufferSwTileMark", u8"VisBufferSwTileMark");
		_tileClearPipeline = makeCompute("CsVisBufferSwTileClear", u8"VisBufferSwTileClear");
		_rasterPipeline = makeCompute("CsVisBufferSwRaster", u8"VisBufferSwRaster");
		_rasterPackedPipeline = makeCompute("CsVisBufferSwRasterPacked", u8"VisBufferSwRasterPacked");
		_rasterScanlinePipeline = makeCompute("CsVisBufferSwRasterScanline", u8"VisBufferSwRasterScanline");

		// materialize: フルスクリーン。PS が payload(R32_UINT)と SV_Depth(D32)を無条件に書く。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.VisBufferSwMaterialize", "VsVisBufferSwMaterialize");
		desc.pixelShader = shaders.GetBytecode("Passes.VisBufferSwMaterialize", "PsVisBufferSwMaterialize");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		// SV_Depth を無条件に書く(reverse-Z)。深度テスト有効 + Always でないと D3D は深度書き込みを
		// 無効化する(DepthEnable=FALSE は書き込みも殺す)。
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Always;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = kVisBufferFormat;
		desc.depthFormat = kGBufferDepthFormat;
		desc.debugName = u8"VisBufferSwMaterialize";
		_materializePipeline = psoCache.GetOrCreate(desc);

		// merge(Stage2 ハイブリッド): HW ターゲットへ深度テスト Greater(reverse-Z=近い方が勝つ)で追記。
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater;
		desc.debugName = u8"VisBufferSwMerge";
		_mergePipeline = psoCache.GetOrCreate(desc);
		desc.vertexShader = shaders.GetBytecode("Passes.VisBufferSwMaterialize", "VsVisBufferSwTileMaterialize");
		desc.debugName = u8"VisBufferSwTileMerge";
		_tileMergePipeline = psoCache.GetOrCreate(desc);
	}

	VisBufferSwRasterPass::~VisBufferSwRasterPass()
	{
	}

	RGBufferHandle VisBufferSwRasterPass::CreateTileMarks(RenderGraph& graph, const uint32_t width, const uint32_t height)
	{
		const uint32_t tilesX{ (width + kVisBufferSwTileSize - 1) / kVisBufferSwTileSize };
		const uint32_t tilesY{ (height + kVisBufferSwTileSize - 1) / kVisBufferSwTileSize };
		rhi::BufferDesc desc{};
		desc.sizeInBytes = static_cast<uint64_t>((tilesX * tilesY + 31) / 32) * 4;
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
		desc.memory = rhi::MemoryAccess::GpuOnly;
		return graph.CreateBuffer(u8"VisBufferSwTileMarks", desc);
	}

	VisBufferOutput VisBufferSwRasterPass::AddPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj)
	{
		VisBufferOutput output{};

		// 全 SW: クリア+SW ラスタ(共通部)→ materialize で最終ターゲットへ展開。
		const RasterOutput raster{ AddClearAndRasterPasses(
			graph, width, height, scene, cull, viewProj, /*useSlotClass*/ false, u8"VisBufferSw64") };

		// ---- materialize(fullscreen: 64bit → R32_UINT VisBuffer + D32 深度)。 ----
		rhi::TextureDesc visDesc{};
		visDesc.width = width;
		visDesc.height = height;
		visDesc.format = kVisBufferFormat;
		visDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		output.visBuffer = graph.CreateTexture(u8"VisBuffer", visDesc);

		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = kGBufferDepthFormat;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 0.0f; // reverse-Z
		output.depth = graph.CreateTexture(u8"VisBufferDepth", depthDesc);

		struct MaterializeData { RGBufferReadAccess sw{}; };
		graph.AddRasterPass<MaterializeData>(u8"VisBufferSwMaterialize",
			[&](RasterPassBuilder& builder, MaterializeData& data)
			{
				builder.UseColorTarget(graph.CreateRTV(output.visBuffer), rhi::RenderTargetAction::Clear_Store);
				builder.UseDepthTarget(graph.CreateDSV(output.depth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				data.sw = builder.Read(raster.pixels, rhi::PipelineAccess::SrvPixel);
			},
			[device = &_device, pipeline = _materializePipeline, width, height](
				const RenderGraphRegistry& registry, const MaterializeData& data, rhi::CommandContext& ctx)
			{
				MaterializeConstants constants{};
				constants.swVisBufferSrv = registry.GetSrvIndex(data.sw);
				constants.outputWidth = width;
				constants.outputHeight = height;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Draw(3, 1, 0, 0); // フルスクリーン三角形
			});

		return output;
	}

	void VisBufferSwRasterPass::AddMergePass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
		const VisBufferOutput& hwTarget, const bool clearTarget, const RGBufferHandle precomputedTileMarks)
	{
		_lastTileMarks = {};
		_lastTileArgs = {};
		if (!cull.slotClass.IsValid())
		{
			return; // ハイブリッド分類なし(カリング側が slotClass を書いていない)= SW 担当なし
		}
		// SW 担当スロットのみ: クリア+SW ラスタ(共通部)→ HW ターゲットへマージ追記。
		const RasterOutput raster{ AddClearAndRasterPasses(
			graph, width, height, scene, cull, viewProj, /*useSlotClass*/ true, u8"VisBufferSw64Merge", precomputedTileMarks) };
		_lastTileMarks = raster.tileMarks;
		_lastTileArgs = raster.tileArgs;

		// merge: HW ターゲット(hwTarget)へ深度テスト Greater で追記。SW 未書き画素は discard で HW を保持。
		struct MergeData
		{
			RGBufferReadAccess sw{};
			RGBufferReadAccess marks{};
			RGBufferReadAccess args{};
		};
		const bool partial{ raster.tileMarks.IsValid() };
		graph.AddRasterPass<MergeData>(u8"VisBufferSwMerge",
			[&](RasterPassBuilder& builder, MergeData& data)
			{
				builder.UseColorTarget(graph.CreateRTV(hwTarget.visBuffer), clearTarget
					? rhi::RenderTargetAction::Clear_Store : rhi::RenderTargetAction::Load_Store);
				builder.UseDepthTarget(graph.CreateDSV(hwTarget.depth), clearTarget
					? rhi::DepthStencilTargetAction::Clear_Store : rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.sw = builder.Read(raster.pixels, rhi::PipelineAccess::SrvPixel);
				if (partial)
				{
					data.marks = builder.Read(raster.tileMarks, rhi::PipelineAccess::SrvNonPixel);
					data.args = builder.Read(raster.tileArgs, rhi::PipelineAccess::IndirectArgs);
				}
			},
			[device = &_device, pipeline = partial ? _tileMergePipeline : _mergePipeline, width, height](
				const RenderGraphRegistry& registry, const MergeData& data, rhi::CommandContext& ctx)
			{
				MaterializeConstants constants{};
				constants.swVisBufferSrv = registry.GetSrvIndex(data.sw);
				constants.outputWidth = width;
				constants.outputHeight = height;
				constants.discardEmpty = 1u; // SW 未書き = HW を保持(上書きしない)
				if (data.marks.IsValid())
				{
					constants.tileMarksSrv = registry.GetSrvIndex(data.marks);
					constants.tilesX = (width + kVisBufferSwTileSize - 1) / kVisBufferSwTileSize;
				}
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				if (data.args.IsValid()) { ctx.DrawIndirect(registry.GetBuffer(data.args), 16, 1); }
				else { ctx.Draw(3, 1, 0, 0); }
			});
	}

	VisBufferSwRasterPass::RasterOutput VisBufferSwRasterPass::AddClearAndRasterPasses(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
		const bool useSlotClass, const char8_t* bufferName, const RGBufferHandle precomputedTileMarks)
	{
		// スクリーンサイズの 64bit バッファ(depth<<32 | payload)。SW ラスタが InterlockedMax64 で書く。
		rhi::BufferDesc swDesc{};
		swDesc.sizeInBytes = static_cast<uint64_t>(width) * height * 8;
		swDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess;
		swDesc.memory = rhi::MemoryAccess::GpuOnly;
		swDesc.debugName = bufferName;
		RasterOutput output{};
		output.pixels = graph.CreateBuffer(bufferName, swDesc);
		const bool swPartition{ useSlotClass && cull.swDispatchArgs.IsValid() };
		const bool wavePack{ swPartition && _wavePack };
		const bool partial{ useSlotClass && _partialTiles };
		const bool precomputedMarks{ partial && precomputedTileMarks.IsValid() };
		const uint32_t tilesX{ (width + kVisBufferSwTileSize - 1) / kVisBufferSwTileSize };
		const uint32_t tilesY{ (height + kVisBufferSwTileSize - 1) / kVisBufferSwTileSize };
		SwRasterConstants base{};
		base.viewProj = viewProj;
		base.outputWidth = width;
		base.outputHeight = height;
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.visibleMeshletCapacity = cull.capacity;
		base.slotsSrv = scene.SlotsSrv();
		base.hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u;
		base.hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u;
		base.windSrv = scene.FoliageWindSrv();
		base.cameraPos = scene.ImpostorCameraPos();
		base.impostorViewsPerAxis = scene.ImpostorViewsPerAxis();
		base.forceClipPath = _forceClipPath ? 1u : 0u;
		base.testCountersUav = 0xFFFFFFFFu;
		base.tilesX = tilesX;
		base.tilesY = tilesY;
		base.tileMarkClustersPerGroup = wavePack ? kVisBufferSwPackClustersPerGroup : 1u;
		if (partial)
		{
			output.tileMarks = precomputedMarks ? precomputedTileMarks : CreateTileMarks(graph, width, height);
			output.tileArgs = precomputedMarks ? cull.swTileArgs : RGBufferHandle{};
		}
		if (partial && !output.tileArgs.IsValid())
		{
			// 密な SW 区画はカリングの詰め処理で引数も作る。疎な互換経路だけ別途初期化する。
			rhi::BufferDesc tileDesc{};
			tileDesc.sizeInBytes = 32;
			tileDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
			tileDesc.memory = rhi::MemoryAccess::GpuOnly;
			tileDesc.usage |= rhi::BufferUsage::Indirect;
			output.tileArgs = graph.CreateBuffer(u8"VisBufferSwTileArgs", tileDesc);
			struct InitData
			{
				RGBufferWriteAccess marks{};
				RGBufferWriteAccess args{};
				RGBufferReadAccess counters{};
			};
			graph.AddComputePass<InitData>(u8"VisBufferSwTileInit",
				[&](ComputePassBuilder& builder, InitData& data)
				{
					if (!precomputedMarks) { data.marks = builder.Write(output.tileMarks, rhi::PipelineAccess::UavCompute); }
					data.args = builder.Write(output.tileArgs, rhi::PipelineAccess::UavCompute);
					if (swPartition) { data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute); }
				},
				[device = &_device, pipeline = _tileInitPipeline, base, tilesX, tilesY](
					const RenderGraphRegistry& registry, const InitData& data, rhi::CommandContext& ctx)
				{
					SwRasterConstants constants{ base };
					// カリング済みの印は保持する。無効 index は印の初期化を省く契約。
					constants.tileMarksUav = data.marks.IsValid() ? registry.GetUavIndex(data.marks) : 0xFFFFFFFFu;
					constants.tileArgsUav = registry.GetUavIndex(data.args);
					constants.slotBaseFromCounters = data.counters.IsValid() ? 1u : 0u;
					constants.countersSrv = data.counters.IsValid() ? registry.GetSrvIndex(data.counters) : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, ((tilesX * tilesY + 31) / 32 + 63) / 64);
				});
		}

		// ---- SW ラスタ(compute・DispatchIndirect: グループ数 = カリングのスロット数・2D タイル化)。
		// useSlotClass = ハイブリッド(カリングが分類した SW スロットのみ描く。判定はカリングの1箇所)。 ----
		struct RasterData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess slotClass{};
			RGBufferWriteAccess target{}; // mark = bitset、raster = 64bit pixels
			RGBufferReadAccess dispatchArgs{};
			RGBufferReadAccess counters{}; // SW 区画の先頭(2 区画に詰めたときだけ)
			RGBufferWriteAccess testCounters{}; // 検証用(SetTestCountersForTests)
		};
		const auto addGeometryPass = [&](const bool markOnly)
		{
			const rhi::PipelineHandle pipeline{ markOnly ? _tileMarkPipeline
				: wavePack ? _rasterPackedPipeline : (_scanline ? _rasterScanlinePipeline : _rasterPipeline) };
			graph.AddComputePass<RasterData>(markOnly ? u8"VisBufferSwTileMark" : u8"VisBufferSwRaster",
				[&](ComputePassBuilder& builder, RasterData& data)
				{
					data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
					if (useSlotClass) { data.slotClass = builder.Read(cull.slotClass, rhi::PipelineAccess::SrvCompute); }
					data.target = builder.ReadWrite(markOnly ? output.tileMarks : output.pixels, rhi::PipelineAccess::UavCompute);
					data.dispatchArgs = builder.Read(swPartition ? cull.swDispatchArgs : cull.meshDispatchArgs,
						rhi::PipelineAccess::IndirectArgs);
					if (swPartition) { data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute); }
					if (!markOnly && _testCounters.IsValid()) { data.testCounters = builder.ReadWrite(_testCounters, rhi::PipelineAccess::UavCompute); }
				},
				[device = &_device, pipeline, base, markOnly](
					const RenderGraphRegistry& registry, const RasterData& data, rhi::CommandContext& ctx)
				{
					SwRasterConstants constants{ base };
					constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
					constants.useSlotClass = data.slotClass.IsValid() ? 1u : 0u;
					constants.slotClassSrv = data.slotClass.IsValid() ? registry.GetSrvIndex(data.slotClass) : 0u;
					constants.slotBaseFromCounters = data.counters.IsValid() ? 1u : 0u;
					constants.countersSrv = data.counters.IsValid() ? registry.GetSrvIndex(data.counters) : 0u;
					constants.testCountersUav = data.testCounters.IsValid() ? registry.GetUavIndex(data.testCounters) : 0xFFFFFFFFu;
					if (markOnly) { constants.tileMarksUav = registry.GetUavIndex(data.target); }
					else { constants.swVisBufferUav = registry.GetUavIndex(data.target); }
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(registry.GetBuffer(data.dispatchArgs), 0);
				});
		};
		if (partial && !precomputedMarks) { addGeometryPass(true); }

		struct ClearData
		{
			RGBufferWriteAccess sw{};
			RGBufferReadAccess marks{};
			RGBufferReadAccess args{};
		};
		graph.AddComputePass<ClearData>(u8"VisBufferSwClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.sw = builder.Write(output.pixels, rhi::PipelineAccess::UavCompute);
				if (partial)
				{
					data.marks = builder.Read(output.tileMarks, rhi::PipelineAccess::SrvCompute);
					data.args = builder.Read(output.tileArgs, rhi::PipelineAccess::IndirectArgs);
				}
			},
			[device = &_device, pipeline = partial ? _tileClearPipeline : _clearPipeline, base, width, height](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				SwRasterConstants constants{ base };
				constants.swVisBufferUav = registry.GetUavIndex(data.sw);
				if (data.marks.IsValid()) { constants.tileMarksUav = registry.GetSrvIndex(data.marks); }
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				if (data.args.IsValid()) { ctx.DispatchIndirect(registry.GetBuffer(data.args), 0); }
				else { DispatchTiled2D(ctx, (width * height + 63) / 64); }
			});
		addGeometryPass(false);
		return output;
	}
}
