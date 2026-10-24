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
	}

	VisBufferSwRasterPass::~VisBufferSwRasterPass()
	{
	}

	VisBufferOutput VisBufferSwRasterPass::AddPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj)
	{
		VisBufferOutput output{};

		// 全 SW: クリア+SW ラスタ(共通部)→ materialize で最終ターゲットへ展開。
		const RGBufferHandle swBuffer{ AddClearAndRasterPasses(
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
				data.sw = builder.Read(swBuffer, rhi::PipelineAccess::SrvPixel);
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
		const VisBufferOutput& hwTarget)
	{
		if (!cull.slotClass.IsValid())
		{
			return; // ハイブリッド分類なし(カリング側が slotClass を書いていない)= SW 担当なし
		}
		// SW 担当スロットのみ: クリア+SW ラスタ(共通部)→ HW ターゲットへマージ追記。
		const RGBufferHandle swBuffer{ AddClearAndRasterPasses(
			graph, width, height, scene, cull, viewProj, /*useSlotClass*/ true, u8"VisBufferSw64Merge") };

		// merge: HW ターゲット(hwTarget)へ深度テスト Greater で追記。SW 未書き画素は discard で HW を保持。
		struct MergeData { RGBufferReadAccess sw{}; };
		graph.AddRasterPass<MergeData>(u8"VisBufferSwMerge",
			[&](RasterPassBuilder& builder, MergeData& data)
			{
				builder.UseColorTarget(graph.CreateRTV(hwTarget.visBuffer), rhi::RenderTargetAction::Load_Store);
				builder.UseDepthTarget(graph.CreateDSV(hwTarget.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.sw = builder.Read(swBuffer, rhi::PipelineAccess::SrvPixel);
			},
			[device = &_device, pipeline = _mergePipeline, width, height](
				const RenderGraphRegistry& registry, const MergeData& data, rhi::CommandContext& ctx)
			{
				MaterializeConstants constants{};
				constants.swVisBufferSrv = registry.GetSrvIndex(data.sw);
				constants.outputWidth = width;
				constants.outputHeight = height;
				constants.discardEmpty = 1u; // SW 未書き = HW を保持(上書きしない)
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Draw(3, 1, 0, 0);
			});
	}

	RGBufferHandle VisBufferSwRasterPass::AddClearAndRasterPasses(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
		const bool useSlotClass, const char8_t* bufferName)
	{
		// スクリーンサイズの 64bit バッファ(depth<<32 | payload)。SW ラスタが InterlockedMax64 で書く。
		rhi::BufferDesc swDesc{};
		swDesc.sizeInBytes = static_cast<uint64_t>(width) * height * 8;
		swDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess;
		swDesc.memory = rhi::MemoryAccess::GpuOnly;
		swDesc.debugName = bufferName;
		const RGBufferHandle swBuffer{ graph.CreateBuffer(bufferName, swDesc) };

		// ---- 0 クリア(compute・2D タイル化 = 4K はピクセル数/64 が 1D の 65535 上限を超える)。 ----
		struct ClearData { RGBufferWriteAccess sw{}; };
		graph.AddComputePass<ClearData>(u8"VisBufferSwClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.sw = builder.Write(swBuffer, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _clearPipeline, width, height](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				SwRasterConstants constants{};
				constants.swVisBufferUav = registry.GetUavIndex(data.sw);
				constants.outputWidth = width;
				constants.outputHeight = height;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, (width * height + 63) / 64);
			});

		// ---- SW ラスタ(compute・DispatchIndirect: グループ数 = カリングのスロット数・2D タイル化)。
		// useSlotClass = ハイブリッド(カリングが分類した SW スロットのみ描く。判定はカリングの1箇所)。 ----
		struct RasterData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess slotClass{};
			RGBufferWriteAccess sw{};
			RGBufferReadAccess dispatchArgs{};
			RGBufferReadAccess counters{}; // SW 区画の先頭(2 区画に詰めたときだけ)
			RGBufferWriteAccess testCounters{}; // 検証用(SetTestCountersForTests)
		};
		// hybrid でカリングが密リストを [HW 担当][SW 担当] に詰めていれば、SW 区画だけを起動する(位置 = counters[byte16] から)。
		const bool swPartition{ useSlotClass && cull.swDispatchArgs.IsValid() };
		// wave 詰め版は SW 区画だけを読む(区画 = [counters[byte16], counters[byte8]))。起動の引数はカリングが
		// ceil(SW 担当 / kVisBufferSwPackClustersPerGroup) で書いている(SetWavePack と SwClustersPerGroup の対)。
		const bool wavePack{ swPartition && _wavePack };
		graph.AddComputePass<RasterData>(u8"VisBufferSwRaster",
			[&](ComputePassBuilder& builder, RasterData& data)
			{
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				if (useSlotClass) { data.slotClass = builder.Read(cull.slotClass, rhi::PipelineAccess::SrvCompute); }
				data.sw = builder.ReadWrite(swBuffer, rhi::PipelineAccess::UavCompute); // クリア済みへ atomic
				data.dispatchArgs = builder.Read(swPartition ? cull.swDispatchArgs : cull.meshDispatchArgs,
					rhi::PipelineAccess::IndirectArgs);
				if (swPartition) { data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute); }
				if (_testCounters.IsValid()) { data.testCounters = builder.ReadWrite(_testCounters, rhi::PipelineAccess::UavCompute); }
			},
			[device = &_device, pipeline = wavePack ? _rasterPackedPipeline : (_scanline ? _rasterScanlinePipeline : _rasterPipeline), instancesSrv = scene.InstancesSrv(), meshesSrv = scene.MeshesSrv(),
				width, height, viewProj, capacity = cull.capacity,
				slotsSrv = scene.SlotsSrv(), hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u,
				hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u, windSrv = scene.FoliageWindSrv(),
				impostorCameraPos = scene.ImpostorCameraPos(), impostorViews = scene.ImpostorViewsPerAxis(),
				forceClipPath = _forceClipPath ? 1u : 0u](
				const RenderGraphRegistry& registry, const RasterData& data, rhi::CommandContext& ctx)
			{
				SwRasterConstants constants{};
				constants.forceClipPath = forceClipPath;
				constants.testCountersUav = data.testCounters.IsValid() ? registry.GetUavIndex(data.testCounters) : 0xFFFFFFFFu;
				constants.viewProj = viewProj;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				constants.meshesSrv = meshesSrv;
				constants.swVisBufferUav = registry.GetUavIndex(data.sw);
				constants.outputWidth = width;
				constants.outputHeight = height;
				constants.useSlotClass = data.slotClass.IsValid() ? 1u : 0u;
				constants.slotClassSrv = data.slotClass.IsValid() ? registry.GetSrvIndex(data.slotClass) : 0u;
				constants.slotBaseFromCounters = data.counters.IsValid() ? 1u : 0u;
				constants.countersSrv = data.counters.IsValid() ? registry.GetSrvIndex(data.counters) : 0u;
				constants.visibleMeshletCapacity = capacity; // 2D タイル化 dispatch の端数ガード
				// Masked スロットは SW では描かない(HW のマスクラスタが AddMaskedPass で追記する)。
				constants.slotsSrv = slotsSrv;
				constants.hasMaskedBuckets = hasMaskedBuckets;
				constants.hasTwoSidedBuckets = hasTwoSidedBuckets; // 背面三角形を巻き順反転で描く
				constants.windSrv = windSrv;
				constants.cameraPos = impostorCameraPos;
				constants.impostorViewsPerAxis = impostorViews;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.dispatchArgs), 0);
			});
		return swBuffer;
	}
}
