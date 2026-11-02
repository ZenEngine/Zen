#include "VisBufferPass.h"
#include <ZnRenderer/PsoCache.h>
#include "MeshletCullPass.h"
#include "MeshletScene.h"
#include "../GBuffer/GBufferPass.h" // kGBufferDepthFormat(深度は G-Buffer と同一契約)
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <Passes/VisBufferRaster.MsVisBufferRaster.g.h>

namespace zen
{
	namespace
	{
		using VisBufferRasterConstants = generated::targets::windows_dx12::gVisBufferRasterCB;

		/** masked バケット 1 個ぶんの dispatch 記述(graph フレームメモリで execute へ運ぶ)。 */
		struct MaskedBucketDispatch final
		{
			rhi::PipelineHandle pipeline{};
			uint32_t bucketIndex{ 0 };
		};

		/**
		* scene の masked バケット集合を graph フレーム配列へ写す(execute ラムダのキャプチャを小さく保つ)。
		* 全バケットを走査する(バケット数に上限は無い。無効 PSO = opaque / 参照 0 の死にバケット)。
		*/
		[[nodiscard]] Span<const MaskedBucketDispatch> CollectMaskedBuckets(RenderGraph& graph, const MeshletScene& scene)
		{
			if (!scene.HasMaskedBuckets())
			{
				return {};
			}
			const Span<const rhi::PipelineHandle> pipelines{ scene.MaskedRasterBuckets() };
			uint32_t count{ 0 };
			for (const rhi::PipelineHandle& pipeline : pipelines)
			{
				count += pipeline.IsValid() ? 1u : 0u;
			}
			const Span<MaskedBucketDispatch> dispatches{ graph.AllocateFrameArray<MaskedBucketDispatch>(count) };
			uint32_t written{ 0 };
			for (uint32_t bucket = 0; bucket < pipelines.size(); ++bucket)
			{
				if (pipelines[bucket].IsValid())
				{
					dispatches[written++] = MaskedBucketDispatch{ pipelines[bucket], bucket };
				}
			}
			return Span<const MaskedBucketDispatch>{ dispatches.data(), dispatches.size() };
		}
	}

	VisBufferPass::VisBufferPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// メッシュシェーダ経路(1 グループ = 1 メッシュレット)。IA もトポロジ指定も存在しない
		// (出力トポロジは MS が宣言する)。
		rhi::MeshPipelineDesc desc{};
		desc.meshShader = shaders.GetBytecode("Passes.VisBufferRaster", "MsVisBufferRaster");
		desc.pixelShader = shaders.GetBytecode("Passes.VisBufferRaster", "PsVisBufferRaster");
		// レガシー G-Buffer と同じ back cull に揃える。CullMode::None だと両面貼り(反転面が同一平面)の
		// 裏面が深度タイの競合に参加し、勝者がフレームごとに入れ替わる=反転法線のフレームが混ざってちらつく。
		desc.raster.cullMode = rhi::CullMode::Back;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = kVisBufferFormat;
		desc.depthFormat = kGBufferDepthFormat;
		desc.debugName = u8"VisBufferRaster";
		_pipeline = psoCache.GetOrCreate(desc);
		// TwoSided バケット専用(Foliage.md M1): 同じ MS/PS/深度で cull None。片面と混ぜない(上のちらつき理由)ので
		// 両面スロットだけを描く別 dispatch(twoSidedPass=1)にする。
		desc.raster.cullMode = rhi::CullMode::None;
		desc.debugName = u8"VisBufferRasterTwoSided";
		_pipelineTwoSided = psoCache.GetOrCreate(desc);

		rhi::ComputePipelineDesc clearDesc{};
		clearDesc.computeShader = shaders.GetBytecode("Passes.VisBufferRaster", "CsOverdrawClear");
		clearDesc.debugName = u8"VisBufferOverdrawClear";
		_overdrawClearPipeline = psoCache.GetOrCreate(clearDesc);
		rhi::ComputePipelineDesc mergeDesc{};
		mergeDesc.computeShader = shaders.GetBytecode("Passes.VisBufferRaster", "CsMergePayload");
		mergeDesc.debugName = u8"VisBufferMergePayload";
		_mergePayloadPipeline = psoCache.GetOrCreate(mergeDesc);
	}

	VisBufferPass::~VisBufferPass()
	{
	}

	VisBufferOutput VisBufferPass::AddPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
		const bool useHybridClass, const MaterialBufferRef& materials, const float timeSeconds,
		const bool countOverdraw)
	{
		const VisBufferOutput output{ CreateOutput(graph, width, height, countOverdraw) };
		AddRasterToTargetPass(graph, scene, cull, output, viewProj, useHybridClass, materials, timeSeconds, true);
		return output;
	}

	VisBufferOutput VisBufferPass::CreateOutput(
		RenderGraph& graph, const uint32_t width, const uint32_t height, const bool countOverdraw)
	{
		VisBufferOutput output{};

		// Overdraw デバッグビュー: 画素毎カウンタ(uint × w×h)を確保してクリア(そのモードのフレームだけ)。
		if (countOverdraw)
		{
			rhi::BufferDesc overdrawDesc{};
			overdrawDesc.sizeInBytes = static_cast<uint64_t>(width) * height * 4;
			overdrawDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess;
			overdrawDesc.memory = rhi::MemoryAccess::GpuOnly;
			output.overdraw = graph.CreateBuffer(u8"VisBufferOverdraw", overdrawDesc);
			output.overdrawWidth = width;
			struct OverdrawClearData { RGBufferWriteAccess overdraw{}; };
			graph.AddComputePass<OverdrawClearData>(u8"VisBufferOverdrawClear",
				[&](ComputePassBuilder& builder, OverdrawClearData& data)
				{
					data.overdraw = builder.Write(output.overdraw, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _overdrawClearPipeline, pixelCount = width * height](
					const RenderGraphRegistry& registry, const OverdrawClearData& data, rhi::CommandContext& ctx)
				{
					VisBufferRasterConstants constants{};
					constants.overdrawUav = registry.GetUavIndex(data.overdraw);
					constants.overdrawPixelCount = pixelCount;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, (pixelCount + 63) / 64);
				});
		}

		output.width = width;
		output.height = height;
		rhi::TextureDesc visDesc{};
		visDesc.width = width;
		visDesc.height = height;
		visDesc.format = kVisBufferFormat;
		visDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource
			| rhi::TextureUsage::UnorderedAccess; // UAV = 相2 専用 payload の合流先(CsMergePayload)
		// 無効 payload = 0(既定クリア値。uint RTV の float クリア変換に依存しないためのエンコード規約)。
		output.visBuffer = graph.CreateTexture(u8"VisBuffer", visDesc);

		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = kGBufferDepthFormat;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 0.0f; // reverse-Z
		output.depth = graph.CreateTexture(u8"VisBufferDepth", depthDesc);
		return output;
	}

	void VisBufferPass::AddRasterToTargetPass(
		RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
		const VisBufferOutput& output, const Matrix44f& viewProj, const bool useHybridClass,
		const MaterialBufferRef& materials, const float timeSeconds, const bool clearTarget)
	{
		const uint32_t materialBufferSrv{ materials.srvIndex };
		const uint32_t width{ output.width };

		struct VisBufferPassData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess slotClass{};
			RGBufferReadAccess meshDispatchArgs{};
			RGBufferWriteAccess overdraw{};
		};
		const bool hybrid{ useHybridClass && cull.slotClass.IsValid() };
		// hybrid でカリングが密リストを [HW 担当][SW 担当] に詰めていれば、HW 担当の数だけ起動する(SW 担当の全数を起動して
		// 読み飛ばす無駄を無くす。起動端数に見える SW 担当は分類の検査 / Masked のバケット照合で読み飛ばす)。
		const RGBufferHandle rasterDispatchArgs{
			hybrid && cull.hwDispatchArgs.IsValid() ? cull.hwDispatchArgs : cull.meshDispatchArgs };
		const uint32_t hasMaskedBuckets{ scene.HasMaskedBuckets() ? 1u : 0u };
		const Span<const MaskedBucketDispatch> maskedBuckets{ CollectMaskedBuckets(graph, scene) };
		graph.AddRasterPass<VisBufferPassData>(u8"VisBufferRaster",
			[&](RasterPassBuilder& builder, VisBufferPassData& data)
			{
				// masked PS が共有マテリアルバッファを直読み: MaterialSystem::Flush の copy との順序を宣言する。
				(void)DeclareMaterialBufferRead(builder, materials);
				builder.UseColorTarget(graph.CreateRTV(output.visBuffer), clearTarget
					? rhi::RenderTargetAction::Clear_Store : rhi::RenderTargetAction::Load_Store);
				builder.UseDepthTarget(graph.CreateDSV(output.depth), clearTarget
					? rhi::DepthStencilTargetAction::Clear_Store : rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvNonPixel);
				if (hybrid) { data.slotClass = builder.Read(cull.slotClass, rhi::PipelineAccess::SrvNonPixel); }
				data.meshDispatchArgs = builder.Read(rasterDispatchArgs, rhi::PipelineAccess::IndirectArgs);
				// クリア済みカウンタへの加算 = ReadWrite(Write 宣言だとクリアパスが自動カリングされる)。
				if (output.overdraw.IsValid()) { data.overdraw = builder.ReadWrite(output.overdraw, rhi::PipelineAccess::UavGraphics); }
			},
			[device = &_device, pipeline = _pipeline, pipelineTwoSided = _pipelineTwoSided,
				instancesSrv = scene.InstancesSrv(), meshesSrv = scene.MeshesSrv(), viewProj,
				capacity = cull.capacity, slotsSrv = scene.SlotsSrv(), hasMaskedBuckets, maskedBuckets,
				hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u, windSrv = scene.FoliageWindSrv(),
				impostorCameraPos = scene.ImpostorCameraPos(), impostorViews = scene.ImpostorViewsPerAxis(),
				materialBufferSrv, timeSeconds, width](
				const RenderGraphRegistry& registry, const VisBufferPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.timeSeconds = timeSeconds;
				constants.overdrawUav = data.overdraw.IsValid() ? registry.GetUavIndex(data.overdraw) : 0xFFFFFFFFu;
				constants.overdrawWidth = width;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				constants.meshesSrv = meshesSrv;
				// ハイブリッド分類はカリングが書いた slotClass を読むだけ(SW スロットをスキップ)。
				constants.useSlotClass = data.slotClass.IsValid() ? 1u : 0u;
				constants.slotClassSrv = data.slotClass.IsValid() ? registry.GetSrvIndex(data.slotClass) : 0u;
				constants.visibleMeshletCapacity = capacity; // 2D タイル化 dispatch の端数ガード
				// Masked スロットは opaque uber PSO では描かない(下のバケット毎 dispatch が描く)。
				constants.slotsSrv = slotsSrv;
				constants.hasMaskedBuckets = hasMaskedBuckets;
				constants.hasTwoSidedBuckets = hasTwoSidedBuckets;
				constants.windSrv = windSrv;
				constants.cameraPos = impostorCameraPos;
				constants.impostorViewsPerAxis = impostorViews;
				constants.materialBufferSrv = materialBufferSrv;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// **1 コマンド**。グループ数(2D タイル化)はカリングのスキャンが書く。1 グループ = 1 スロット。
				ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
				// TwoSided バケット: cull None の PSO で同一 args を再 dispatch(片面スロットは MS が縮退)。
				if (hasTwoSidedBuckets != 0)
				{
					constants.twoSidedPass = 1u;
					ctx.SetPipeline(pipelineTwoSided);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
					constants.twoSidedPass = 0u;
				}

				// Masked バケット: バケット毎に cook 産マスク評価 PS のメッシュ PSO で同一 args を再 dispatch
				// (対象バケット以外のスロットは MS が縮退 = リゾルブの bucket-discard と同型)。
				for (const MaskedBucketDispatch& masked : maskedBuckets)
				{
					constants.maskedRasterBucket = masked.bucketIndex;
					ctx.SetPipeline(masked.pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
				}
			});
	}

	RGTextureHandle VisBufferPass::AddAppendPass(
		RenderGraph& graph, const MeshletScene& scene,
		const RGBufferHandle compactedList, const RGBufferHandle meshDispatchArgs, const RGBufferHandle counters,
		const uint32_t capacity, const VisBufferOutput& target, const Matrix44f& viewProj,
		const MaterialBufferRef& materials, const float timeSeconds, const bool separatePayload)
	{
		const uint32_t materialBufferSrv{ materials.srvIndex };
		// 相2 専用 payload(本体と同寸・同フォーマット・クリア値 0)。追記リゾルブの入力になる。
		RGTextureHandle phase2Payload{};
		if (separatePayload)
		{
			rhi::TextureDesc desc{};
			desc.width = target.width;
			desc.height = target.height;
			desc.format = kVisBufferFormat;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			phase2Payload = graph.CreateTexture(u8"VisBufferPhase2Payload", desc);
		}
		struct VisBufferAppendData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess counters{};
			RGBufferReadAccess meshDispatchArgs{};
			RGBufferWriteAccess overdraw{};
		};
		const uint32_t hasMaskedBuckets{ scene.HasMaskedBuckets() ? 1u : 0u };
		const Span<const MaskedBucketDispatch> maskedBuckets{ CollectMaskedBuckets(graph, scene) };
		graph.AddRasterPass<VisBufferAppendData>(u8"VisBufferRasterAppend",
			[&](RasterPassBuilder& builder, VisBufferAppendData& data)
			{
				// masked PS が共有マテリアルバッファを直読み: MaterialSystem::Flush の copy との順序を宣言する。
				(void)DeclareMaterialBufferRead(builder, materials);
				// 相1 の VisBuffer/深度を保持して追記(Load_Store)。深度テスト(Greater)で手前が勝つ。
				// clearPayload はインターリーブ順用: payload だけ 0 へ戻す(クリア値は生成時 desc の 0 =
				// 空きマーカー)。相2 リゾルブは相2 が実際に勝った画素だけを評価する。
				if (separatePayload)
				{
					builder.UseColorTarget(graph.CreateRTV(phase2Payload), rhi::RenderTargetAction::Clear_Store);
				}
				else
				{
					builder.UseColorTarget(graph.CreateRTV(target.visBuffer), rhi::RenderTargetAction::Load_Store);
				}
				builder.UseDepthTarget(graph.CreateDSV(target.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.visibleList = builder.Read(compactedList, rhi::PipelineAccess::SrvNonPixel);
				data.counters = builder.Read(counters, rhi::PipelineAccess::SrvNonPixel); // byte8 = slotBase(n1)
				data.meshDispatchArgs = builder.Read(meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
				if (target.overdraw.IsValid()) { data.overdraw = builder.ReadWrite(target.overdraw, rhi::PipelineAccess::UavGraphics); }
			},
			[device = &_device, pipeline = _pipeline, pipelineTwoSided = _pipelineTwoSided,
				instancesSrv = scene.InstancesSrv(), meshesSrv = scene.MeshesSrv(), viewProj, capacity,
				slotsSrv = scene.SlotsSrv(), hasMaskedBuckets, maskedBuckets, materialBufferSrv, timeSeconds,
				hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u, windSrv = scene.FoliageWindSrv(), impostorCameraPos = scene.ImpostorCameraPos(), impostorViews = scene.ImpostorViewsPerAxis(),
				width = target.overdrawWidth](
				const RenderGraphRegistry& registry, const VisBufferAppendData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.timeSeconds = timeSeconds;
				constants.overdrawUav = data.overdraw.IsValid() ? registry.GetUavIndex(data.overdraw) : 0xFFFFFFFFu;
				constants.overdrawWidth = width;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				constants.meshesSrv = meshesSrv;
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.slotBaseFromCounters = 1u; // slot = counters[byte8] + flatGroup(追記領域を描く)
				constants.visibleMeshletCapacity = capacity; // 2D タイル化 dispatch の端数ガード
				constants.slotsSrv = slotsSrv;
				constants.hasMaskedBuckets = hasMaskedBuckets;
				constants.hasTwoSidedBuckets = hasTwoSidedBuckets;
				constants.windSrv = windSrv;
				constants.cameraPos = impostorCameraPos;
				constants.impostorViewsPerAxis = impostorViews;
				constants.materialBufferSrv = materialBufferSrv;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
				if (hasTwoSidedBuckets != 0)
				{
					constants.twoSidedPass = 1u;
					ctx.SetPipeline(pipelineTwoSided);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
					constants.twoSidedPass = 0u;
				}

				for (const MaskedBucketDispatch& masked : maskedBuckets)
				{
					constants.maskedRasterBucket = masked.bucketIndex;
					ctx.SetPipeline(masked.pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
				}
			});

		if (!separatePayload)
		{
			return RGTextureHandle{};
		}
		// 相2 専用 payload の非 0 画素を本体へ合流(後段は相1+相2 の最終 payload を読む契約)。
		struct MergePayloadData
		{
			RGTextureSRV src{};
			RGTextureUAV dst{};
		};
		const uint32_t width{ target.width };
		const uint32_t pixelCount{ target.width * target.height };
		graph.AddComputePass<MergePayloadData>(u8"VisBufferMergePayload",
			[&](ComputePassBuilder& builder, MergePayloadData& data)
			{
				data.src = builder.Read(graph.CreateSRV(phase2Payload), rhi::PipelineAccess::SrvCompute);
				data.dst = builder.ReadWrite(graph.CreateUAV(target.visBuffer)); // 相1 分を保持して上書き
			},
			[device = &_device, pipeline = _mergePayloadPipeline, width, pixelCount](
				const RenderGraphRegistry& registry, const MergePayloadData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.mergeSrcSrv = registry.GetSrvIndex(data.src);
				constants.mergeDstUav = registry.GetUavIndex(data.dst);
				constants.mergeWidth = width;
				constants.mergePixelCount = pixelCount;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, (pixelCount + 63) / 64);
			});
		return phase2Payload;
	}

	void VisBufferPass::AddMaskedPass(
		RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
		const VisBufferOutput& target, const Matrix44f& viewProj, const MaterialBufferRef& materials,
		const float timeSeconds)
	{
		const uint32_t materialBufferSrv{ materials.srvIndex };
		if (!scene.HasMaskedBuckets())
		{
			return; // masked バケット無し = パス自体を積まない(全 SW モードの通常ケース)
		}
		const uint32_t hasMaskedBuckets{ 1u };
		const Span<const MaskedBucketDispatch> maskedBuckets{ CollectMaskedBuckets(graph, scene) };
		struct VisBufferMaskedData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess meshDispatchArgs{};
		};
		graph.AddRasterPass<VisBufferMaskedData>(u8"VisBufferRasterMasked",
			[&](RasterPassBuilder& builder, VisBufferMaskedData& data)
			{
				// masked PS が共有マテリアルバッファを直読み: MaterialSystem::Flush の copy との順序を宣言する。
				(void)DeclareMaterialBufferRead(builder, materials);
				// SW materialize 済みのターゲットへ追記(Load_Store)。深度テスト(Greater)で正しく合成。
				builder.UseColorTarget(graph.CreateRTV(target.visBuffer), rhi::RenderTargetAction::Load_Store);
				builder.UseDepthTarget(graph.CreateDSV(target.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvNonPixel);
				data.meshDispatchArgs = builder.Read(cull.meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
			},
			[device = &_device, instancesSrv = scene.InstancesSrv(), meshesSrv = scene.MeshesSrv(), viewProj, capacity = cull.capacity,
				slotsSrv = scene.SlotsSrv(), hasMaskedBuckets, maskedBuckets, materialBufferSrv, timeSeconds,
				windSrv = scene.FoliageWindSrv(), impostorCameraPos = scene.ImpostorCameraPos(), impostorViews = scene.ImpostorViewsPerAxis()](
				const RenderGraphRegistry& registry, const VisBufferMaskedData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.timeSeconds = timeSeconds;
				constants.windSrv = windSrv;
				constants.cameraPos = impostorCameraPos;
				constants.impostorViewsPerAxis = impostorViews;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				constants.meshesSrv = meshesSrv;
				constants.visibleMeshletCapacity = capacity;
				constants.slotsSrv = slotsSrv;
				constants.hasMaskedBuckets = hasMaskedBuckets;
				constants.materialBufferSrv = materialBufferSrv;
				for (const MaskedBucketDispatch& masked : maskedBuckets)
				{
					constants.maskedRasterBucket = masked.bucketIndex;
					ctx.SetPipeline(masked.pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
				}
			});
	}
}
