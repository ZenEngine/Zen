#include "MeshletShadowPass.h"
#include "ShadowDrawSupport.h" // ApplyShadowCulling
#include <ZnRenderer/PsoCache.h>
#include "../VisBuffer/MeshletCullPass.h"
#include "../VisBuffer/MeshletScene.h"
#include "../Pipeline/PipelineCommon.h" // GCVarShadowMaskedTailMips
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <Passes/MeshletShadowRaster.MsMeshletShadowRaster.g.h>
#include <Passes/MeshletShadowBin.CsShadowBinPrepare.g.h>
#include <Passes/MeshletShadowSwRaster.CsShadowSwRaster.g.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	namespace
	{
		using MeshletShadowRasterConstants = generated::targets::windows_dx12::gMeshletShadowRasterCB;
		using MeshletShadowBinConstants = generated::targets::windows_dx12::gMeshletShadowBinCB;
		using MeshletShadowSwConstants = generated::targets::windows_dx12::gShadowSwCB;
		// HW の深度 PSO と同じ値(SW ラスタが同じバイアスを自前で掛ける)。
		constexpr int32_t kShadowDepthBias{ 32 };
		constexpr float kShadowSlopeScaledDepthBias{ 2.5f };

		constexpr rhi::BufferUsage kUavSrv{ rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess };

		[[nodiscard]] rhi::BufferDesc MeshletShadowPassMakeRawBufferDesc(const uint64_t sizeInBytes, const rhi::BufferUsage usage)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeInBytes;
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
	}

	MeshletShadowPass::MeshletShadowPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// depth-only(CSM/スポット)。レガシー ShadowDepthPipeline と**同一のラスタ契約**:
		// 面の扱い(片面は表面だけ。鏡映インスタンスは MS が添字を入れ替えるので非鏡映と同じ PSO)・
		// パンケーキング(depthClipEnable=false)・標準 Z(Less)・バイアスも同値(2.5/32)。PS 無し。
		rhi::MeshPipelineDesc desc{};
		desc.meshShader = shaders.GetBytecode("Passes.MeshletShadowRaster", "MsMeshletShadowRaster");
		ApplyShadowCulling(desc, ShadowCullVariant::SingleSided);
		desc.raster.depthClipEnable = false;
		desc.raster.depthBias = kShadowDepthBias;
		desc.raster.slopeScaledDepthBias = kShadowSlopeScaledDepthBias;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
		desc.numColorTargets = 0;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshletShadowDepthPipeline";
		_depthPipeline = psoCache.GetOrCreate(desc);
		ApplyShadowCulling(desc, ShadowCullVariant::TwoSided);
		desc.debugName = u8"MeshletShadowDepthTwoSidedPipeline";
		_depthTwoSidedPipeline = psoCache.GetOrCreate(desc);

		// ポイント距離マップ(R16F + D32)。レガシー ShadowDistancePipeline と同契約(バイアス無し)。
		rhi::MeshPipelineDesc distanceDesc{};
		distanceDesc.meshShader = shaders.GetBytecode("Passes.MeshletShadowRaster", "MsMeshletShadowRaster");
		distanceDesc.pixelShader = shaders.GetBytecode("Passes.MeshletShadowRaster", "PsMeshletShadowDistance");
		ApplyShadowCulling(distanceDesc, ShadowCullVariant::SingleSided);
		distanceDesc.depthStencil.depthTestEnable = true;
		distanceDesc.depthStencil.depthWriteEnable = true;
		distanceDesc.depthStencil.depthCompareOp = rhi::CompareOp::Less;
		distanceDesc.numColorTargets = 1;
		distanceDesc.colorFormats[0] = rhi::TextureFormat::R16_Float;
		distanceDesc.depthFormat = rhi::TextureFormat::D32_Float;
		distanceDesc.debugName = u8"MeshletShadowDistancePipeline";
		_distancePipeline = psoCache.GetOrCreate(distanceDesc);
		ApplyShadowCulling(distanceDesc, ShadowCullVariant::TwoSided);
		distanceDesc.debugName = u8"MeshletShadowDistanceTwoSidedPipeline";
		_distanceTwoSidedPipeline = psoCache.GetOrCreate(distanceDesc);

		const auto makeBinPipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.MeshletShadowBin", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_binPreparePipeline = makeBinPipeline("CsShadowBinPrepare", u8"MeshletShadowBinPrepare");
		_binClassifyPipeline = makeBinPipeline("CsShadowBinClassify", u8"MeshletShadowBinClassify");
		_binReservePipeline = makeBinPipeline("CsShadowBinReserve", u8"MeshletShadowBinReserve");
		_binScatterPipeline = makeBinPipeline("CsShadowBinScatter", u8"MeshletShadowBinScatter");

		rhi::ComputePipelineDesc swClear{};
		swClear.computeShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "CsShadowSwClear");
		swClear.debugName = u8"MeshletShadowSwClear";
		_swClearPipeline = psoCache.GetOrCreate(swClear);
		rhi::ComputePipelineDesc swRaster{};
		swRaster.computeShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "CsShadowSwRaster");
		swRaster.debugName = u8"MeshletShadowSwRaster";
		_swRasterPipeline = psoCache.GetOrCreate(swRaster);
		swRaster.computeShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "CsShadowSwRasterPacked");
		swRaster.debugName = u8"MeshletShadowSwRasterPacked";
		_swRasterPackedPipeline = psoCache.GetOrCreate(swRaster);
		swRaster.computeShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "CsShadowSwRasterScanline");
		swRaster.debugName = u8"MeshletShadowSwRasterScanline";
		_swRasterScanlinePipeline = psoCache.GetOrCreate(swRaster);
		rhi::ComputePipelineDesc swTileList{};
		swTileList.computeShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "CsShadowSwTileList");
		swTileList.debugName = u8"MeshletShadowSwTileList";
		_swTileListPipeline = psoCache.GetOrCreate(swTileList);
		// 合成: 印の立ったタイルの四角形 + SV_Depth(深度テスト Less)。バイアスは SW ラスタが掛け済み(PS が深度を書くと HW のバイアスは掛からない)。
		rhi::GraphicsPipelineDesc merge{};
		merge.vertexShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "VsShadowSwMerge");
		merge.pixelShader = shaders.GetBytecode("Passes.MeshletShadowSwRaster", "PsShadowSwMerge");
		merge.topology = rhi::PrimitiveTopology::TriangleList;
		merge.raster.cullMode = rhi::CullMode::None;
		merge.depthStencil.depthTestEnable = true;
		merge.depthStencil.depthWriteEnable = true;
		merge.depthStencil.depthCompareOp = rhi::CompareOp::Less;
		merge.numColorTargets = 0;
		merge.depthFormat = rhi::TextureFormat::D32_Float;
		merge.debugName = u8"MeshletShadowSwMerge";
		_swMergePipeline = psoCache.GetOrCreate(merge);
	}

	MeshletShadowPass::~MeshletShadowPass()
	{
	}

	MeshletShadowDraw MeshletShadowPass::Declare(RasterPassBuilder& builder,
		const MeshletScene& scene, const MeshletCullOutputs& cull,
		const RGBufferHandle cascadeFit, const uint32_t cascadeFitOffsetBytes,
		const MeshletShadowMaterialInputs& material, const MeshletShadowBins& bins, const MeshletShadowSw& sw) const
	{
		MeshletShadowDraw draw{};
		if (cull.capacity == 0)
		{
			return draw; // 空シーン(execute 側は no-op)
		}
		draw.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvNonPixel);
		draw.meshDispatchArgs = builder.Read(cull.meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
		draw.instancesSrv = scene.InstancesSrv();
		draw.meshesSrv = scene.MeshesSrv();
		draw.windSrv = scene.FoliageWindSrv();
		draw.capacity = cull.capacity;
		draw.slotsSrv = scene.SlotsSrv();
		draw.hasTwoSidedBuckets = scene.HasTwoSidedBuckets();
		draw.hasMaskedBuckets = scene.HasMaskedBuckets();
		draw.scene = &scene;
		draw.material = material;
		if (bins.IsValid())
		{
			draw.binnedList = builder.Read(bins.binnedList, rhi::PipelineAccess::SrvNonPixel);
			draw.binRanges = builder.Read(bins.binRanges, rhi::PipelineAccess::SrvNonPixel);
			draw.binArgs = builder.Read(bins.binArgs, rhi::PipelineAccess::IndirectArgs);
			draw.binCount = bins.binCount;
			draw.opaqueBinBase = bins.opaqueBinBase;
		}
		if (sw.IsValid())
		{
			// 合成の PS が読んだテクセルを空に戻す(全カスケードで 1 枚の SW 深度 = Docs/Design/ShadowSwRasterSpeedup.md §5)。
			draw.swDepth = builder.ReadWrite(sw.depth, rhi::PipelineAccess::UavGraphics);
			draw.swTileList = builder.Read(sw.tileList, rhi::PipelineAccess::SrvNonPixel);
			draw.swMergeArgs = builder.Read(sw.mergeArgs, rhi::PipelineAccess::IndirectArgs);
			draw.swWidth = sw.width;
			draw.swHeight = sw.height;
			draw.swTilesX = sw.tilesX;
			if (cull.hwDispatchArgs.IsValid())
			{
				draw.hwDispatchArgs = builder.Read(cull.hwDispatchArgs, rhi::PipelineAccess::IndirectArgs);
			}
		}
		if (cascadeFit.IsValid()) // 真 SDSM: MS が viewProj をフィットバッファから読む
		{
			draw.cascadeFit = builder.Read(cascadeFit, rhi::PipelineAccess::SrvNonPixel);
			draw.cascadeFitOffsetBytes = cascadeFitOffsetBytes;
		}
		return draw;
	}

	// 共通経路: draw(宣言済みリソース)から定数を充填して DispatchMeshIndirect 1 コマンド。
	// グループ数(詰め後の生存クラスタ数・2D タイル)はカリングのスキャンが書く。
	void MeshletShadowPass::Dispatch(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
		rhi::CommandContext& ctx, const rhi::PipelineHandle pipeline, const rhi::PipelineHandle twoSidedPipeline,
		MeshletShadowRasterConstants& constants, const bool maskedBuckets) const
	{
		if (!draw.visibleList.IsValid() || draw.capacity == 0)
		{
			return;
		}
		constants.opaqueBin = 0xFFFFFFFFu; // 0 は有効なビン = 明示的に「全体の起動」(下の不透明のビンの起動だけが上書き)
		constants.visibleListSrv = registry.GetSrvIndex(draw.visibleList);
		constants.instancesSrv = draw.instancesSrv;
		constants.meshesSrv = draw.meshesSrv;
		constants.windSrv = draw.windSrv;
		constants.visibleMeshletCapacity = draw.capacity;
		// 真 SDSM: 有効時のみ SRV index を入れる(0xFFFFFFFF = 無効。生成構造体はゼロ初期化 = 0 は
		// 有効な index なので、無効値の明示が必須)。
		constants.cascadeFitSrv = draw.cascadeFit.IsValid()
			? registry.GetSrvIndex(draw.cascadeFit) : 0xFFFFFFFFu;
		constants.cascadeFitOffsetBytes = draw.cascadeFitOffsetBytes;
		constants.slotsSrv = draw.slotsSrv;
		constants.hasTwoSidedBuckets = draw.hasTwoSidedBuckets ? 1u : 0u;
		constants.twoSidedPass = 0u;
		// 共有 MS は Masked のスロットを飛ばす(深度は下のバケット毎 dispatch、距離マップは従来経路の packet が描く)。
		constants.hasMaskedBuckets = draw.hasMaskedBuckets ? 1u : 0u;
		constants.materialBufferSrv = draw.material.materialBufferSrv;
		constants.timeSeconds = draw.material.timeSeconds;
		// SW ラスタ済み(深度の経路だけ): SW 担当の深度を合成パスで書き、HW は HW 担当の区画だけを起動する
		// (カリングが [HW 担当][SW 担当] に詰めている。Masked は常に HW 担当 = 下のビン)。
		if (maskedBuckets && draw.swDepth.IsValid())
		{
			// 印の立ったタイルだけを描く(タイル数 = 一覧のパスが書いた DrawIndirect の引数。SW が 0 件なら 0 枚)。
			MeshletShadowSwConstants mergeConstants{};
			mergeConstants.swDepthUav = registry.GetUavIndex(draw.swDepth);
			mergeConstants.tileListSrv = registry.GetSrvIndex(draw.swTileList);
			mergeConstants.outputWidth = draw.swWidth;
			mergeConstants.outputHeight = draw.swHeight;
			mergeConstants.tilesX = draw.swTilesX;
			ctx.SetPipeline(_swMergePipeline);
			UploadPassConstants(_device, ctx, mergeConstants);
			ctx.DrawIndirect(registry.GetBuffer(draw.swMergeArgs), 0, 1);
		}
		if (maskedBuckets && draw.opaqueBinBase != 0xFFFFFFFFu && draw.binArgs.IsValid())
		{
			// 不透明のビン(Docs/Design/ShadowOpaqueBins.md): 片面のビンを片面の PSO、両面のビンを両面の PSO で 1 回ずつ起動する
			// (各ビンは自分のクラスタだけ = 全体を 2 回起動しない。SW 担当はビンに入っていない)。
			constants.binnedListSrv = registry.GetSrvIndex(draw.binnedList);
			constants.binRangesSrv = registry.GetSrvIndex(draw.binRanges);
			const rhi::BufferHandle binArgs{ registry.GetBuffer(draw.binArgs) };
			for (uint32_t twoSided{ 0 }; twoSided < 2u; ++twoSided)
			{
				constants.opaqueBin = draw.opaqueBinBase + twoSided;
				constants.twoSidedPass = twoSided;
				ctx.SetPipeline(twoSided != 0 ? twoSidedPipeline : pipeline);
				UploadPassConstants(_device, ctx, constants);
				ctx.DispatchMeshIndirect(binArgs, static_cast<uint64_t>(constants.opaqueBin) * MeshletShadowBins::kArgsStrideBytes);
			}
			constants.opaqueBin = 0xFFFFFFFFu;
		}
		else
		{
			const rhi::BufferHandle opaqueArgs{ registry.GetBuffer(
				(maskedBuckets && draw.hwDispatchArgs.IsValid()) ? draw.hwDispatchArgs : draw.meshDispatchArgs) };
			ctx.SetPipeline(pipeline);
			UploadPassConstants(_device, ctx, constants);
			ctx.DispatchMeshIndirect(opaqueArgs, 0);
			// 両面スロット: cull None の PSO で同一 args を再 dispatch(片面スロットは MS が 0 三角形。VisBufferPass と同じ形)。
			if (draw.hasTwoSidedBuckets)
			{
				constants.twoSidedPass = 1u;
				ctx.SetPipeline(twoSidedPipeline);
				UploadPassConstants(_device, ctx, constants);
				ctx.DispatchMeshIndirect(opaqueArgs, 0);
			}
		}
		// Masked: 影 PSO のあるバケットごとに、そのビン(Masked のクラスタだけを並べた区画)を自分の DispatchMesh 引数で起動する
		// (片面/両面はバケットの PSO 側の cull で決まる。0 個のビンは 0 グループ = wave を立てない)。
		// マテリアルのバッファが無い = マスクを評価できない、ビンが無い = 振り分けていない ので描かない。
		if (maskedBuckets && draw.hasMaskedBuckets && draw.scene != nullptr && draw.binArgs.IsValid()
			&& draw.material.materialBufferSrv != 0xFFFFFFFFu)
		{
			constants.twoSidedPass = 0u;
			constants.binnedListSrv = registry.GetSrvIndex(draw.binnedList);
			constants.binRangesSrv = registry.GetSrvIndex(draw.binRanges);
			const rhi::BufferHandle binArgs{ registry.GetBuffer(draw.binArgs) };
			const Span<const rhi::PipelineHandle> buckets{ draw.scene->MaskedShadowBuckets() };
			for (uint32_t bucket{ 0 }; bucket < buckets.size(); ++bucket)
			{
				const uint32_t hwBin{ bucket * MeshletShadowBins::kRasterKinds + 0u };
				if (!buckets[bucket].IsValid() || hwBin >= draw.binCount)
				{
					continue;
				}
				constants.maskedShadowBucket = bucket;
				constants.maskedTailMips = GCVarShadowMaskedTailMips.Get() != 0 ? 1u : 0u;
				ctx.SetPipeline(buckets[bucket]);
				UploadPassConstants(_device, ctx, constants);
				ctx.DispatchMeshIndirect(binArgs, static_cast<uint64_t>(hwBin) * MeshletShadowBins::kArgsStrideBytes);
			}
		}
	}

	void MeshletShadowPass::ExecuteDepth(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
		rhi::CommandContext& ctx, const Matrix44f& viewProj) const
	{
		MeshletShadowRasterConstants constants{};
		constants.viewProj = viewProj;
		Dispatch(registry, draw, ctx, _depthPipeline, _depthTwoSidedPipeline, constants, /*maskedBuckets*/ true);
	}

	void MeshletShadowPass::AddDepthAppendPass(RenderGraph& graph, const MeshletScene& scene,
		const MeshletCullOutputs& phase1, const MeshletDeferredCullOutputs& deferred,
		const RGTextureHandle shadowMap, const Matrix44f& viewProj, const MeshletShadowMaterialInputs& material) const
	{
		// 相 2 の追記領域 [n1, n1+n2) もビンに分ける(範囲 = 相 2 の args・先頭 = counters[byte8])。不透明のビンはマテリアル入力と
		// 無関係に要る(Masked のビンの起動だけがマテリアル入力を要る = Dispatch が判定する)。
		const MeshletShadowBins bins{ AddBinPasses(graph, scene, phase1, deferred.meshDispatchArgs, /*appendRange*/ true) };
		struct AppendPassData
		{
			MeshletShadowDraw draw{};
			RGBufferReadAccess counters{};
		};
		graph.AddRasterPass<AppendPassData>(u8"MeshletShadowAppend",
			[&](RasterPassBuilder& builder, AppendPassData& data)
			{
				// 相1の深度(packets + meshlet 相1)を保持して追記(Load_Store)。深度 Less で正しく合成。
				(void)builder.UseDepthTarget(graph.CreateDSV(shadowMap),
					rhi::DepthStencilTargetAction::Load_Store, 1.0f);
				data.draw.visibleList = builder.Read(phase1.visibleList, rhi::PipelineAccess::SrvNonPixel);
				data.draw.meshDispatchArgs = builder.Read(deferred.meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
				data.draw.instancesSrv = scene.InstancesSrv();
				data.draw.meshesSrv = scene.MeshesSrv();
				data.draw.windSrv = scene.FoliageWindSrv();
				data.draw.capacity = phase1.capacity;
				data.draw.slotsSrv = scene.SlotsSrv();
				data.draw.hasTwoSidedBuckets = scene.HasTwoSidedBuckets();
				data.draw.hasMaskedBuckets = scene.HasMaskedBuckets();
				data.draw.scene = &scene;
				data.draw.material = material;
				if (bins.IsValid())
				{
					data.draw.binnedList = builder.Read(bins.binnedList, rhi::PipelineAccess::SrvNonPixel);
					data.draw.binRanges = builder.Read(bins.binRanges, rhi::PipelineAccess::SrvNonPixel);
					data.draw.binArgs = builder.Read(bins.binArgs, rhi::PipelineAccess::IndirectArgs);
					data.draw.binCount = bins.binCount;
					data.draw.opaqueBinBase = bins.opaqueBinBase;
				}
				data.counters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvNonPixel);
			},
			[this, viewProj](
				const RenderGraphRegistry& registry, const AppendPassData& data, rhi::CommandContext& ctx)
			{
				if (!data.counters.IsValid())
				{
					return;
				}
				MeshletShadowRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.slotBaseFromCounters = 1u; // slot = counters[byte8] + flatGroup(追記領域を描く)
				Dispatch(registry, data.draw, ctx, _depthPipeline, _depthTwoSidedPipeline, constants, /*maskedBuckets*/ true);
			});
	}

	void MeshletShadowPass::ExecuteDistance(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
		rhi::CommandContext& ctx, const Matrix44f& viewProj,
		const Vector3f& lightPosition, const float invRange) const
	{
		MeshletShadowRasterConstants constants{};
		constants.viewProj = viewProj;
		constants.lightPosition = lightPosition;
		constants.invRange = invRange;
		// 距離マップ: Masked のバケットは描かない(距離版のマスク PS は無い。Masked のサブメッシュは従来経路の
		// MeshShadowDistanceMasked packet が描く = MeshFeature)。
		Dispatch(registry, draw, ctx, _distancePipeline, _distanceTwoSidedPipeline, constants, /*maskedBuckets*/ false);
	}

	MeshletShadowBins MeshletShadowPass::AddBinPasses(RenderGraph& graph, const MeshletScene& scene,
		const MeshletCullOutputs& cull, const RGBufferHandle rangeArgs, const bool appendRange, const bool opaqueBins) const
	{
		MeshletShadowBins bins{};
		const Span<const rhi::PipelineHandle> buckets{ scene.MaskedShadowBuckets() };
		bool anyMaskedShadow{ false };
		for (const rhi::PipelineHandle& pipeline : buckets)
		{
			anyMaskedShadow = anyMaskedShadow || pipeline.IsValid();
		}
		// 不透明のビンは両面があるときだけ(無ければ全体の 1 回の起動が最小 = ビン分けの費用を払わない)。
		const bool withOpaqueBins{ opaqueBins && scene.HasTwoSidedBuckets() };
		if ((!anyMaskedShadow && !withOpaqueBins) || cull.capacity == 0 || !rangeArgs.IsValid() || !cull.visibleList.IsValid())
		{
			return bins;
		}
		// Masked のビン = バケット表の全長(空き・不透明・影 PSO の無い Masked も含む)× 2。不透明の 2 ビンはその後ろ。
		const uint32_t maskedBinCount{ static_cast<uint32_t>(buckets.size()) * MeshletShadowBins::kRasterKinds };
		bins.binCount = maskedBinCount + (withOpaqueBins ? 2u : 0u);
		bins.opaqueBinBase = withOpaqueBins ? maskedBinCount : 0xFFFFFFFFu;
		// SW ラスタ: カリングが [HW][SW] に詰めている = SW 区画(slot >= counters[byte16])の不透明は SW ラスタが描く。
		const bool opaqueHwOnly{ withOpaqueBins && cull.swDispatchArgs.IsValid() };
		const uint64_t binnedCapacity{ static_cast<uint64_t>(cull.capacity) * MeshletShadowBins::kMembershipBudget };
		bins.binnedList = graph.CreateBuffer(u8"MeshletShadowBinnedList",
			MeshletShadowPassMakeRawBufferDesc(binnedCapacity * 4, kUavSrv));
		bins.binRanges = graph.CreateBuffer(u8"MeshletShadowBinRanges",
			MeshletShadowPassMakeRawBufferDesc(static_cast<uint64_t>(bins.binCount) * 8, kUavSrv));
		bins.binArgs = graph.CreateBuffer(u8"MeshletShadowBinArgs",
			MeshletShadowPassMakeRawBufferDesc(static_cast<uint64_t>(bins.binCount) * MeshletShadowBins::kArgsStrideBytes,
				kUavSrv | rhi::BufferUsage::Indirect));
		// 末尾 2 語 = {延べ所属数, 超過}(Reserve が毎回書く)。
		const RGBufferHandle binCounters{ graph.CreateBuffer(u8"MeshletShadowBinCounters",
			MeshletShadowPassMakeRawBufferDesc((static_cast<uint64_t>(bins.binCount) + 2u) * 4, kUavSrv)) };
		const RGBufferHandle classifyArgs{ graph.CreateBuffer(u8"MeshletShadowBinClassifyArgs",
			MeshletShadowPassMakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect)) };

		MeshletShadowBinConstants base{};
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.slotsSrv = scene.SlotsSrv();
		base.slotBaseFromCounters = appendRange ? 1u : 0u;
		base.visibleMeshletCapacity = cull.capacity;
		base.binCount = bins.binCount;
		base.opaqueBinBase = bins.opaqueBinBase;
		base.opaqueHwOnly = opaqueHwOnly ? 1u : 0u;
		base.binnedCapacity = static_cast<uint32_t>(std::min<uint64_t>(binnedCapacity, 0xFFFFFFFFull));

		struct PrepareData
		{
			RGBufferReadAccess rangeArgs{};
			RGBufferWriteAccess binCounters{};
			RGBufferWriteAccess classifyArgs{};
		};
		graph.AddComputePass<PrepareData>(u8"MeshletShadowBinPrepare",
			[&](ComputePassBuilder& builder, PrepareData& data)
			{
				data.rangeArgs = builder.Read(rangeArgs, rhi::PipelineAccess::SrvCompute);
				data.binCounters = builder.Write(binCounters, rhi::PipelineAccess::UavCompute);
				data.classifyArgs = builder.Write(classifyArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _binPreparePipeline, base](
				const RenderGraphRegistry& registry, const PrepareData& data, rhi::CommandContext& ctx)
			{
				MeshletShadowBinConstants constants{ base };
				constants.rangeArgsSrv = registry.GetSrvIndex(data.rangeArgs);
				constants.binCountersUav = registry.GetUavIndex(data.binCounters);
				constants.classifyArgsUav = registry.GetUavIndex(data.classifyArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((constants.binCount + 2u + 63u) / 64u, 1, 1);
			});

		// Classify / Scatter は同じ入力で同じ要素を走査する(Scatter は Reserve 後のカーソルで書く)。
		struct WalkData
		{
			RGBufferReadAccess classifyArgs{};
			RGBufferReadAccess rangeArgs{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess counters{};
			RGBufferWriteAccess binCounters{};
			RGBufferWriteAccess binnedList{};
		};
		const auto addWalk = [&](const char8_t* name, const rhi::PipelineHandle pipeline, const bool scatter)
		{
			graph.AddComputePass<WalkData>(name,
				[&](ComputePassBuilder& builder, WalkData& data)
				{
					data.classifyArgs = builder.Read(classifyArgs, rhi::PipelineAccess::IndirectArgs);
					data.rangeArgs = builder.Read(rangeArgs, rhi::PipelineAccess::SrvCompute);
					data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
					if (appendRange || opaqueHwOnly)
					{
						data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute);
					}
					data.binCounters = builder.ReadWrite(binCounters, rhi::PipelineAccess::UavCompute);
					if (scatter)
					{
						data.binnedList = builder.Write(bins.binnedList, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline, base](
					const RenderGraphRegistry& registry, const WalkData& data, rhi::CommandContext& ctx)
				{
					MeshletShadowBinConstants constants{ base };
					constants.rangeArgsSrv = registry.GetSrvIndex(data.rangeArgs);
					constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
					constants.countersSrv = data.counters.IsValid() ? registry.GetSrvIndex(data.counters) : 0u;
					constants.binCountersUav = registry.GetUavIndex(data.binCounters);
					constants.binnedListUav = data.binnedList.IsValid() ? registry.GetUavIndex(data.binnedList) : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(registry.GetBuffer(data.classifyArgs), 0);
				});
		};
		addWalk(u8"MeshletShadowBinClassify", _binClassifyPipeline, /*scatter*/ false);

		struct ReserveData
		{
			RGBufferWriteAccess binCounters{};
			RGBufferWriteAccess binRanges{};
			RGBufferWriteAccess binArgs{};
		};
		graph.AddComputePass<ReserveData>(u8"MeshletShadowBinReserve",
			[&](ComputePassBuilder& builder, ReserveData& data)
			{
				data.binCounters = builder.ReadWrite(binCounters, rhi::PipelineAccess::UavCompute);
				data.binRanges = builder.Write(bins.binRanges, rhi::PipelineAccess::UavCompute);
				data.binArgs = builder.Write(bins.binArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _binReservePipeline, base](
				const RenderGraphRegistry& registry, const ReserveData& data, rhi::CommandContext& ctx)
			{
				MeshletShadowBinConstants constants{ base };
				constants.binCountersUav = registry.GetUavIndex(data.binCounters);
				constants.binRangesUav = registry.GetUavIndex(data.binRanges);
				constants.binArgsUav = registry.GetUavIndex(data.binArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		addWalk(u8"MeshletShadowBinScatter", _binScatterPipeline, /*scatter*/ true);
		return bins;
	}

	MeshletShadowSw MeshletShadowPass::CreateSwTarget(RenderGraph& graph, const uint32_t width, const uint32_t height) const
	{
		MeshletShadowSw target{};
		if (width == 0 || height == 0)
		{
			return target;
		}
		target.width = width;
		target.height = height;
		target.tilesX = (width + kShadowSwTileSize - 1) / kShadowSwTileSize;
		target.tilesY = (height + kShadowSwTileSize - 1) / kShadowSwTileSize;
		const uint32_t markWords{ (target.tilesX * target.tilesY + 31) / 32 };
		target.depth = graph.CreateBuffer(u8"MeshletShadowSwDepth",
			MeshletShadowPassMakeRawBufferDesc(static_cast<uint64_t>(width) * height * 4, kUavSrv | rhi::BufferUsage::CopySrc));
		target.tileMarks = graph.CreateBuffer(u8"MeshletShadowSwTileMarks",
			MeshletShadowPassMakeRawBufferDesc(static_cast<uint64_t>(markWords) * 4, kUavSrv | rhi::BufferUsage::CopySrc));

		MeshletShadowSwConstants base{};
		base.outputWidth = width;
		base.outputHeight = height;
		base.tilesX = target.tilesX;
		base.tilesY = target.tilesY;
		struct ClearData
		{
			RGBufferWriteAccess depth{};
			RGBufferWriteAccess marks{};
		};
		graph.AddComputePass<ClearData>(u8"MeshletShadowSwClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.depth = builder.Write(target.depth, rhi::PipelineAccess::UavCompute);
				data.marks = builder.Write(target.tileMarks, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _swClearPipeline, base](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				MeshletShadowSwConstants constants{ base };
				constants.swDepthUav = registry.GetUavIndex(data.depth);
				constants.tileMarksUav = registry.GetUavIndex(data.marks);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// 印の uint の数 <= テクセル数(タイル 32² テクセルにつき 1 bit)なので、同じ起動で印も 0 にできる。
				DispatchTiled2D(ctx, (constants.outputWidth * constants.outputHeight + 63u) / 64u);
			});
		return target;
	}

	MeshletShadowSw MeshletShadowPass::AddSwRasterPasses(RenderGraph& graph, const MeshletScene& scene,
		const MeshletCullOutputs& cull, const Matrix44f& viewProj, const uint32_t width, const uint32_t height,
		const RGBufferHandle cascadeFit, const uint32_t cascadeFitOffsetBytes) const
	{
		if (cull.capacity == 0 || !cull.visibleList.IsValid() || !cull.swDispatchArgs.IsValid())
		{
			return MeshletShadowSw{}; // ハイブリッド分類で 2 区画に詰めていない = SW 担当が無い(SW 深度も作らない)
		}
		return AddSwRasterPasses(graph, scene, cull, viewProj, CreateSwTarget(graph, width, height), cascadeFit, cascadeFitOffsetBytes);
	}

	MeshletShadowSw MeshletShadowPass::AddSwRasterPasses(RenderGraph& graph, const MeshletScene& scene,
		const MeshletCullOutputs& cull, const Matrix44f& viewProj, const MeshletShadowSw& target,
		const RGBufferHandle cascadeFit, const uint32_t cascadeFitOffsetBytes) const
	{
		if (cull.capacity == 0 || !cull.visibleList.IsValid() || !cull.swDispatchArgs.IsValid() || !target.IsValid())
		{
			return MeshletShadowSw{}; // ハイブリッド分類で 2 区画に詰めていない = SW 担当が無い
		}
		MeshletShadowSw sw{ target };
		sw.tileList = graph.CreateBuffer(u8"MeshletShadowSwTileList",
			MeshletShadowPassMakeRawBufferDesc(static_cast<uint64_t>(sw.tilesX) * sw.tilesY * 4, kUavSrv));
		sw.mergeArgs = graph.CreateBuffer(u8"MeshletShadowSwMergeArgs",
			MeshletShadowPassMakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));

		MeshletShadowSwConstants base{};
		base.viewProj = viewProj;
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.slotsSrv = scene.SlotsSrv();
		base.hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u;
		base.hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u;
		base.windSrv = scene.FoliageWindSrv();
		base.visibleMeshletCapacity = cull.capacity;
		base.outputWidth = sw.width;
		base.outputHeight = sw.height;
		base.tilesX = sw.tilesX;
		base.tilesY = sw.tilesY;
		base.cascadeFitSrv = 0xFFFFFFFFu;
		base.cascadeFitOffsetBytes = cascadeFitOffsetBytes;
		base.depthBias = static_cast<float>(kShadowDepthBias);
		base.slopeScaledDepthBias = kShadowSlopeScaledDepthBias;

		struct RasterData
		{
			RGBufferReadAccess args{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess counters{};
			RGBufferReadAccess cascadeFit{};
			RGBufferWriteAccess depth{};
			RGBufferWriteAccess marks{};
			RGBufferWriteAccess testCounters{}; // 検証用(SetSwTestCountersForTests)
		};
		graph.AddComputePass<RasterData>(u8"MeshletShadowSwRaster",
			[&](ComputePassBuilder& builder, RasterData& data)
			{
				data.args = builder.Read(cull.swDispatchArgs, rhi::PipelineAccess::IndirectArgs);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute);
				if (cascadeFit.IsValid())
				{
					data.cascadeFit = builder.Read(cascadeFit, rhi::PipelineAccess::SrvCompute);
				}
				data.depth = builder.ReadWrite(sw.depth, rhi::PipelineAccess::UavCompute);
				data.marks = builder.ReadWrite(sw.tileMarks, rhi::PipelineAccess::UavCompute);
				if (_swTestCounters.IsValid()) { data.testCounters = builder.ReadWrite(_swTestCounters, rhi::PipelineAccess::UavCompute); }
			},
			[device = &_device, pipeline = _swWavePack ? _swRasterPackedPipeline : (_swScanline ? _swRasterScanlinePipeline : _swRasterPipeline), base](
				const RenderGraphRegistry& registry, const RasterData& data, rhi::CommandContext& ctx)
			{
				MeshletShadowSwConstants constants{ base };
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.swDepthUav = registry.GetUavIndex(data.depth);
				constants.tileMarksUav = registry.GetUavIndex(data.marks);
				constants.cascadeFitSrv = data.cascadeFit.IsValid() ? registry.GetSrvIndex(data.cascadeFit) : 0xFFFFFFFFu;
				constants.testCountersUav = data.testCounters.IsValid() ? registry.GetUavIndex(data.testCounters) : 0xFFFFFFFFu;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// 1 グループ = SW 担当の kShadowSwClustersPerGroup クラスタ(影のカリングが SW 担当の起動引数を ceil(数 / 4) で書く。
				// それより多く起動されても、シェーダは区画の数で sub を無効にする)。
				ctx.DispatchIndirect(registry.GetBuffer(data.args), 0);
			});

		// 印の立ったタイルの一覧と合成の DrawIndirect の引数(読んだ印は 0 に戻す = 次のカスケードは印がまっさらで始まる)。
		struct TileListData
		{
			RGBufferWriteAccess marks{};
			RGBufferWriteAccess list{};
			RGBufferWriteAccess args{};
		};
		graph.AddComputePass<TileListData>(u8"MeshletShadowSwTileList",
			[&](ComputePassBuilder& builder, TileListData& data)
			{
				data.marks = builder.ReadWrite(sw.tileMarks, rhi::PipelineAccess::UavCompute);
				data.list = builder.Write(sw.tileList, rhi::PipelineAccess::UavCompute);
				data.args = builder.Write(sw.mergeArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _swTileListPipeline, base](
				const RenderGraphRegistry& registry, const TileListData& data, rhi::CommandContext& ctx)
			{
				MeshletShadowSwConstants constants{ base };
				constants.tileMarksUav = registry.GetUavIndex(data.marks);
				constants.tileListUav = registry.GetUavIndex(data.list);
				constants.mergeArgsUav = registry.GetUavIndex(data.args);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});
		return sw;
	}
}
