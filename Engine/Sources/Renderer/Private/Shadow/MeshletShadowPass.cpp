#include "MeshletShadowPass.h"
#include <ZnRenderer/PsoCache.h>
#include "../VisBuffer/MeshletCullPass.h"
#include "../VisBuffer/MeshletScene.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <Passes/MeshletShadowRaster.MsMeshletShadowRaster.g.h>
#include <cstdint>

namespace zen
{
	namespace
	{
		using MeshletShadowRasterConstants = generated::targets::windows_dx12::gMeshletShadowRasterCB;
	}

	MeshletShadowPass::MeshletShadowPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// depth-only(CSM/スポット)。レガシー ShadowDepthPipeline と**同一のラスタ契約**:
		// カリング無し(片面キャスターも拾う)・パンケーキング(depthClipEnable=false)・標準 Z(Less)・
		// バイアスも同値(2.5/32 = ShadowSettings/LocalShadowSettings の既定と一致)。PS 無し。
		rhi::MeshPipelineDesc desc{};
		desc.meshShader = shaders.GetBytecode("Passes.MeshletShadowRaster", "MsMeshletShadowRaster");
		desc.raster.cullMode = rhi::CullMode::None;
		desc.raster.depthClipEnable = false;
		desc.raster.depthBias = 32;
		desc.raster.slopeScaledDepthBias = 2.5f;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
		desc.numColorTargets = 0;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshletShadowDepthPipeline";
		_depthPipeline = psoCache.GetOrCreate(desc);

		// ポイント距離マップ(R16F + D32)。レガシー ShadowDistancePipeline と同契約(バイアス無し)。
		rhi::MeshPipelineDesc distanceDesc{};
		distanceDesc.meshShader = shaders.GetBytecode("Passes.MeshletShadowRaster", "MsMeshletShadowRaster");
		distanceDesc.pixelShader = shaders.GetBytecode("Passes.MeshletShadowRaster", "PsMeshletShadowDistance");
		distanceDesc.raster.cullMode = rhi::CullMode::None;
		distanceDesc.depthStencil.depthTestEnable = true;
		distanceDesc.depthStencil.depthWriteEnable = true;
		distanceDesc.depthStencil.depthCompareOp = rhi::CompareOp::Less;
		distanceDesc.numColorTargets = 1;
		distanceDesc.colorFormats[0] = rhi::TextureFormat::R16_Float;
		distanceDesc.depthFormat = rhi::TextureFormat::D32_Float;
		distanceDesc.debugName = u8"MeshletShadowDistancePipeline";
		_distancePipeline = psoCache.GetOrCreate(distanceDesc);
	}

	MeshletShadowPass::~MeshletShadowPass()
	{
	}

	MeshletShadowDraw MeshletShadowPass::Declare(RasterPassBuilder& builder,
		const MeshletScene& scene, const MeshletCullOutputs& cull,
		const RGBufferHandle cascadeFit, const uint32_t cascadeFitOffsetBytes) const
	{
		MeshletShadowDraw draw{};
		if (cull.capacity == 0)
		{
			return draw; // 空シーン(execute 側は no-op)
		}
		draw.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvNonPixel);
		draw.meshDispatchArgs = builder.Read(cull.meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
		draw.instancesSrv = scene.InstancesSrv();
		draw.capacity = cull.capacity;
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
		rhi::CommandContext& ctx, const rhi::PipelineHandle pipeline,
		MeshletShadowRasterConstants& constants) const
	{
		if (!draw.visibleList.IsValid() || draw.capacity == 0)
		{
			return;
		}
		constants.visibleListSrv = registry.GetSrvIndex(draw.visibleList);
		constants.instancesSrv = draw.instancesSrv;
		constants.visibleMeshletCapacity = draw.capacity;
		// 真 SDSM: 有効時のみ SRV index を入れる(0xFFFFFFFF = 無効。生成構造体はゼロ初期化 = 0 は
		// 有効な index なので、無効値の明示が必須)。
		constants.cascadeFitSrv = draw.cascadeFit.IsValid()
			? registry.GetSrvIndex(draw.cascadeFit) : 0xFFFFFFFFu;
		constants.cascadeFitOffsetBytes = draw.cascadeFitOffsetBytes;
		ctx.SetPipeline(pipeline);
		UploadPassConstants(_device, ctx, constants);
		ctx.DispatchMeshIndirect(registry.GetBuffer(draw.meshDispatchArgs), 0);
	}

	void MeshletShadowPass::ExecuteDepth(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
		rhi::CommandContext& ctx, const Matrix44f& viewProj) const
	{
		MeshletShadowRasterConstants constants{};
		constants.viewProj = viewProj;
		Dispatch(registry, draw, ctx, _depthPipeline, constants);
	}

	void MeshletShadowPass::AddDepthAppendPass(RenderGraph& graph, const MeshletScene& scene,
		const MeshletCullOutputs& phase1, const MeshletDeferredCullOutputs& deferred,
		const RGTextureHandle shadowMap, const Matrix44f& viewProj) const
	{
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
				data.draw.capacity = phase1.capacity;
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
				Dispatch(registry, data.draw, ctx, _depthPipeline, constants);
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
		Dispatch(registry, draw, ctx, _distancePipeline, constants);
	}
}
