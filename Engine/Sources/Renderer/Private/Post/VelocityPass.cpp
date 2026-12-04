#include "VelocityPass.h"
#include <ZnRenderer/PsoCache.h>
#include "../VisBuffer/MeshletScene.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <Passes/MeshletVelocity.MsMeshletVelocity.g.h>

namespace zen
{
	namespace
	{
		using MeshletVelocityConstants = generated::targets::windows_dx12::gMeshletVelocityCB;
	}

	VelocityPass::VelocityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// G-Buffer と同一の頂点変換(ジッタ入り viewProj)なので depth EQUAL が成立する。
		// カリング無し=マテリアル側 PSO の cull 設定に依らず同じ三角形群をラスタライズする。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.MeshVelocity", "VsMeshVelocity");
		desc.pixelShader = shaders.GetBytecode("Passes.MeshVelocity", "PsMeshVelocity");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = false;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Equal;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16_Float;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshVelocityPipeline";
		_pipeline = psoCache.GetOrCreate(desc);

		// メッシュレット経路(MS 再ラスタ)。深度/RT/ラスタ契約はレガシーと同一。MS が VisBufferRaster と
		// 同じ変換式で同じクラスタを描く = 深度がビット一致し EQUAL が通る(DAG cut 済みでも成立)。
		rhi::MeshPipelineDesc meshDesc{};
		meshDesc.meshShader = shaders.GetBytecode("Passes.MeshletVelocity", "MsMeshletVelocity");
		meshDesc.pixelShader = shaders.GetBytecode("Passes.MeshletVelocity", "PsMeshletVelocity");
		meshDesc.raster.cullMode = rhi::CullMode::None;
		meshDesc.depthStencil.depthTestEnable = true;
		meshDesc.depthStencil.depthWriteEnable = false;
		meshDesc.depthStencil.depthCompareOp = rhi::CompareOp::Equal;
		meshDesc.numColorTargets = 1;
		meshDesc.colorFormats[0] = rhi::TextureFormat::R16G16_Float;
		meshDesc.depthFormat = rhi::TextureFormat::D32_Float;
		meshDesc.debugName = u8"MeshletVelocityPipeline";
		_meshletPipeline = psoCache.GetOrCreate(meshDesc);
	}

	VelocityPass::~VelocityPass()
	{
	}

	RGTextureHandle VelocityPass::AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
		Span<const DrawPacket> packets, RenderView& view, const MeshletVelocityDraw* meshlet)
	{
		rhi::TextureDesc velocityDesc{};
		velocityDesc.width = view.GetWidth();
		velocityDesc.height = view.GetHeight();
		velocityDesc.format = rhi::TextureFormat::R16G16_Float;
		velocityDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle velocity{ graph.CreateTexture(u8"Velocity", velocityDesc) };

		// packet は MeshFeature が Velocity リストへ提出済み(graph フレームメモリ上の span を受け取る)。
		struct VelocityPassData
		{
			RGTextureHandle velocity{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
			// メッシュレット経路(MS 再ラスタ)。visibleList が無効 = レガシーのみ。
			RGBufferReadAccess meshletVisibleList{};
			RGBufferReadAccess meshletArgs{};
			RGBufferReadAccess meshletCounters{};
			RGBufferReadAccess meshletDeferredArgs{};
			uint32_t meshletInstancesSrv{ 0 };
			uint32_t meshletMeshesSrv{ 0 };
			uint32_t meshletPrevSrv{ 0 };
			uint32_t meshletWindSrv{ 0xFFFFFFFFu }; // 植生の風(cur/prev を同じ式で評価)
			uint32_t meshletCapacity{ 0 };
		};
		const VelocityPassData& pass{ graph.AddRasterPass<VelocityPassData>(
			u8"MeshVelocity",
			[&](RasterPassBuilder& builder, VelocityPassData& passData)
			{
				passData.velocity = builder.UseColorTarget(graph.CreateRTV(velocity), rhi::RenderTargetAction::Clear_Store);
				// depth は EQUAL テストの**読み取り専用**アタッチ(read-only DSV + DsvRead 状態で整合)。
				passData.depth = builder.UseDepthTarget(graph.CreateDSV(sceneDepth), rhi::DepthStencilTargetAction::Load_Store, 0.0f,
					/*readOnly=*/true);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
				if (meshlet != nullptr && meshlet->capacity > 0 && meshlet->scene != nullptr)
				{
					passData.meshletVisibleList = builder.Read(meshlet->visibleList, rhi::PipelineAccess::SrvNonPixel);
					passData.meshletArgs = builder.Read(meshlet->meshDispatchArgs, rhi::PipelineAccess::IndirectArgs);
					passData.meshletCounters = builder.Read(meshlet->counters, rhi::PipelineAccess::SrvNonPixel);
					if (meshlet->deferredArgs.IsValid())
					{
						passData.meshletDeferredArgs = builder.Read(meshlet->deferredArgs, rhi::PipelineAccess::IndirectArgs);
					}
					passData.meshletInstancesSrv = meshlet->scene->InstancesSrv();
					passData.meshletMeshesSrv = meshlet->scene->MeshesSrv();
					passData.meshletPrevSrv = meshlet->scene->PrevTransformsSrv();
					passData.meshletWindSrv = meshlet->scene->FoliageWindSrv();
					passData.meshletCapacity = meshlet->capacity;
				}
			},
			[device = &_device, pipeline = _pipeline, meshletPipeline = _meshletPipeline,
				viewConstantsVa = view.GetViewConstants()](
				const RenderGraphRegistry& registry, const VelocityPassData& passData, rhi::CommandContext& commandContext)
			{
				if (!passData.packets.empty())
				{
					commandContext.SetPipeline(pipeline);              // 全 packet 共通(set-once)
					SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);  // b1: ジッタ入り viewProj + prevViewProj
					for (const DrawPacket& packet : passData.packets)
					{
						packet.Execute(commandContext);
					}
				}
				// メッシュレット経路: 可視リストを VisBufferRaster と同じ MS 変換式で再ラスタ(EQUAL 成立)。
				// moved 判定はシェーダ側(kMeshletInstanceFlagMoved)= 静的クラスタは 0 出力で空回り。
				if (passData.meshletVisibleList.IsValid())
				{
					commandContext.SetPipeline(meshletPipeline);
					SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1(packet 0 件でもここで供給)
					MeshletVelocityConstants constants{};
					constants.visibleListSrv = registry.GetSrvIndex(passData.meshletVisibleList);
					constants.instancesSrv = passData.meshletInstancesSrv;
					constants.meshesSrv = passData.meshletMeshesSrv;
					constants.prevInstancesSrv = passData.meshletPrevSrv;
					constants.windSrv = passData.meshletWindSrv;
					constants.visibleMeshletCapacity = passData.meshletCapacity;
					constants.countersSrv = registry.GetSrvIndex(passData.meshletCounters);
					constants.slotBaseFromCounters = 0u;
					UploadPassConstants(*device, commandContext, constants);
					commandContext.DispatchMeshIndirect(registry.GetBuffer(passData.meshletArgs), 0);
					if (passData.meshletDeferredArgs.IsValid())
					{
						// 二相の復活分([n1, n1+n2))。slotBase = counters[byte8]。
						constants.slotBaseFromCounters = 1u;
						UploadPassConstants(*device, commandContext, constants);
						commandContext.DispatchMeshIndirect(registry.GetBuffer(passData.meshletDeferredArgs), 0);
					}
				}
			}) };
		return pass.velocity;
	}
}
