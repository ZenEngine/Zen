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

		/** scene の masked バケット集合を graph フレーム配列へ写す(execute ラムダのキャプチャを小さく保つ)。 */
		[[nodiscard]] Span<const MaskedBucketDispatch> CollectMaskedBuckets(
			RenderGraph& graph, const MeshletScene& scene, const uint32_t maskedBucketMask)
		{
			if (maskedBucketMask == 0)
			{
				return {};
			}
			const Span<const rhi::PipelineHandle> pipelines{ scene.MaskedRasterBuckets() };
			uint32_t count{ 0 };
			for (uint32_t bucket = 0; bucket < 32; ++bucket)
			{
				count += (maskedBucketMask >> bucket) & 1u;
			}
			const Span<MaskedBucketDispatch> dispatches{ graph.AllocateFrameArray<MaskedBucketDispatch>(count) };
			uint32_t written{ 0 };
			for (uint32_t bucket = 0; bucket < 32; ++bucket)
			{
				if ((maskedBucketMask >> bucket) & 1u)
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
	}

	VisBufferPass::~VisBufferPass()
	{
	}

	VisBufferOutput VisBufferPass::AddPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
		const bool useHybridClass, const uint32_t materialBufferSrv, const float timeSeconds)
	{
		VisBufferOutput output{};

		rhi::TextureDesc visDesc{};
		visDesc.width = width;
		visDesc.height = height;
		visDesc.format = kVisBufferFormat;
		visDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		// 無効 payload = 0(既定クリア値。uint RTV の float クリア変換に依存しないためのエンコード規約)。
		output.visBuffer = graph.CreateTexture(u8"VisBuffer", visDesc);

		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = kGBufferDepthFormat;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 0.0f; // reverse-Z
		output.depth = graph.CreateTexture(u8"VisBufferDepth", depthDesc);

		struct VisBufferPassData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess slotClass{};
			RGBufferReadAccess meshDispatchArgs{};
		};
		const bool hybrid{ useHybridClass && cull.slotClass.IsValid() };
		const uint32_t maskedBucketMask{ scene.MaskedBucketMask() };
		const Span<const MaskedBucketDispatch> maskedBuckets{
			CollectMaskedBuckets(graph, scene, maskedBucketMask) };
		graph.AddRasterPass<VisBufferPassData>(u8"VisBufferRaster",
			[&](RasterPassBuilder& builder, VisBufferPassData& data)
			{
				builder.UseColorTarget(graph.CreateRTV(output.visBuffer), rhi::RenderTargetAction::Clear_Store);
				builder.UseDepthTarget(graph.CreateDSV(output.depth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvNonPixel);
				if (hybrid) { data.slotClass = builder.Read(cull.slotClass, rhi::PipelineAccess::SrvNonPixel); }
				data.meshDispatchArgs = builder.Read(cull.meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
			},
			[device = &_device, pipeline = _pipeline, instancesSrv = scene.InstancesSrv(), viewProj,
				capacity = cull.capacity, slotsSrv = scene.SlotsSrv(), maskedBucketMask, maskedBuckets,
				materialBufferSrv, timeSeconds](
				const RenderGraphRegistry& registry, const VisBufferPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.timeSeconds = timeSeconds;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				// ハイブリッド分類はカリングが書いた slotClass を読むだけ(SW スロットをスキップ)。
				constants.useSlotClass = data.slotClass.IsValid() ? 1u : 0u;
				constants.slotClassSrv = data.slotClass.IsValid() ? registry.GetSrvIndex(data.slotClass) : 0u;
				constants.visibleMeshletCapacity = capacity; // 2D タイル化 dispatch の端数ガード
				// Masked スロットは opaque uber PSO では描かない(下のバケット毎 dispatch が描く)。
				constants.slotsSrv = slotsSrv;
				constants.maskedBucketMask = maskedBucketMask;
				constants.materialBufferSrv = materialBufferSrv;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// **1 コマンド**。グループ数(2D タイル化)はカリングのスキャンが書く。1 グループ = 1 スロット。
				ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);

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

		return output;
	}

	void VisBufferPass::AddAppendPass(
		RenderGraph& graph, const MeshletScene& scene,
		const RGBufferHandle compactedList, const RGBufferHandle meshDispatchArgs, const RGBufferHandle counters,
		const uint32_t capacity, const VisBufferOutput& target, const Matrix44f& viewProj,
		const uint32_t materialBufferSrv, const float timeSeconds)
	{
		struct VisBufferAppendData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess counters{};
			RGBufferReadAccess meshDispatchArgs{};
		};
		const uint32_t maskedBucketMask{ scene.MaskedBucketMask() };
		const Span<const MaskedBucketDispatch> maskedBuckets{
			CollectMaskedBuckets(graph, scene, maskedBucketMask) };
		graph.AddRasterPass<VisBufferAppendData>(u8"VisBufferRasterAppend",
			[&](RasterPassBuilder& builder, VisBufferAppendData& data)
			{
				// 相1 の VisBuffer/深度を保持して追記(Load_Store)。深度テスト(Greater)で手前が勝つ。
				builder.UseColorTarget(graph.CreateRTV(target.visBuffer), rhi::RenderTargetAction::Load_Store);
				builder.UseDepthTarget(graph.CreateDSV(target.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.visibleList = builder.Read(compactedList, rhi::PipelineAccess::SrvNonPixel);
				data.counters = builder.Read(counters, rhi::PipelineAccess::SrvNonPixel); // byte8 = slotBase(n1)
				data.meshDispatchArgs = builder.Read(meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
			},
			[device = &_device, pipeline = _pipeline, instancesSrv = scene.InstancesSrv(), viewProj, capacity,
				slotsSrv = scene.SlotsSrv(), maskedBucketMask, maskedBuckets, materialBufferSrv, timeSeconds](
				const RenderGraphRegistry& registry, const VisBufferAppendData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.timeSeconds = timeSeconds;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.slotBaseFromCounters = 1u; // slot = counters[byte8] + flatGroup(追記領域を描く)
				constants.visibleMeshletCapacity = capacity; // 2D タイル化 dispatch の端数ガード
				constants.slotsSrv = slotsSrv;
				constants.maskedBucketMask = maskedBucketMask;
				constants.materialBufferSrv = materialBufferSrv;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);

				for (const MaskedBucketDispatch& masked : maskedBuckets)
				{
					constants.maskedRasterBucket = masked.bucketIndex;
					ctx.SetPipeline(masked.pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchMeshIndirect(registry.GetBuffer(data.meshDispatchArgs), 0);
				}
			});
	}

	void VisBufferPass::AddMaskedPass(
		RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
		const VisBufferOutput& target, const Matrix44f& viewProj, const uint32_t materialBufferSrv,
		const float timeSeconds)
	{
		const uint32_t maskedBucketMask{ scene.MaskedBucketMask() };
		if (maskedBucketMask == 0)
		{
			return; // masked バケット無し = パス自体を積まない(全 SW モードの通常ケース)
		}
		const Span<const MaskedBucketDispatch> maskedBuckets{
			CollectMaskedBuckets(graph, scene, maskedBucketMask) };
		struct VisBufferMaskedData
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess meshDispatchArgs{};
		};
		graph.AddRasterPass<VisBufferMaskedData>(u8"VisBufferRasterMasked",
			[&](RasterPassBuilder& builder, VisBufferMaskedData& data)
			{
				// SW materialize 済みのターゲットへ追記(Load_Store)。深度テスト(Greater)で正しく合成。
				builder.UseColorTarget(graph.CreateRTV(target.visBuffer), rhi::RenderTargetAction::Load_Store);
				builder.UseDepthTarget(graph.CreateDSV(target.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvNonPixel);
				data.meshDispatchArgs = builder.Read(cull.meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
			},
			[device = &_device, instancesSrv = scene.InstancesSrv(), viewProj, capacity = cull.capacity,
				slotsSrv = scene.SlotsSrv(), maskedBucketMask, maskedBuckets, materialBufferSrv, timeSeconds](
				const RenderGraphRegistry& registry, const VisBufferMaskedData& data, rhi::CommandContext& ctx)
			{
				VisBufferRasterConstants constants{};
				constants.viewProj = viewProj;
				constants.timeSeconds = timeSeconds;
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.instancesSrv = instancesSrv;
				constants.visibleMeshletCapacity = capacity;
				constants.slotsSrv = slotsSrv;
				constants.maskedBucketMask = maskedBucketMask;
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
