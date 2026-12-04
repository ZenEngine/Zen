#include "SelectionOutlinePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
// 合成パスのパス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/SelectionOutline.PsSelectionOutline.g.h>
#include <Passes/SelectionMaskVisBuffer.CsSelectionMaskFromVisBuffer.g.h>
#include <algorithm>
#include <cstring>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		// 縁取りの見た目(オレンジ・2px)。必要になったら設定/CVar 化する。
		constexpr float kOutlineColor[4]{ 1.0f, 0.55f, 0.1f, 1.0f };
		constexpr uint32_t kOutlineThicknessPx{ 2 };
	}

	SelectionOutlinePass::SelectionOutlinePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// マスク PSO(選択シルエット)。深度なし=遮蔽越しでも全シルエットを出す。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.SelectionOutline", "VsSelectionMask");
			desc.pixelShader = shaders.GetBytecode("Passes.SelectionOutline", "PsSelectionMask");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8_Unorm;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"SelectionMaskPipeline";
			_maskPipeline = psoCache.GetOrCreate(desc);
		}

		// 合成 PSO(エッジ検出 → LDR へプリマルチプライド アルファでブレンド。GridPass と同じ規約)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.SelectionOutline", "VsSelectionOutline");
			desc.pixelShader = shaders.GetBytecode("Passes.SelectionOutline", "PsSelectionOutline");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
			desc.blend[0].blendEnable = true;
			desc.blend[0].srcColor = rhi::BlendFactor::One;
			desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].colorOp = rhi::BlendOp::Add;
			desc.blend[0].srcAlpha = rhi::BlendFactor::One;
			desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].alphaOp = rhi::BlendOp::Add;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"SelectionOutlinePipeline";
			_compositePipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
		}
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.SelectionMaskVisBuffer", "CsSelectionMaskFromVisBuffer");
			desc.debugName = u8"SelectionMaskFromVisBufferPipeline";
			_visMaskPipeline = psoCache.GetOrCreate(desc);
		}
	}

	SelectionOutlinePass::~SelectionOutlinePass()
	{
	}

	RGTextureHandle SelectionOutlinePass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		Span<const DrawPacket> packets, RenderView& view, const VisBufferSelectionMask* visMask)
	{
		const bool useVisMask{ visMask != nullptr && visMask->IsUsable() && _visMaskPipeline.IsValid() };
		if (packets.empty() && !useVisMask)
		{
			return ldrColor; // 選択なし = 何もしない(パスも積まない。HasSelection ゲートは mask 側)
		}

		const uint32_t width{ view.GetOutputWidth() };  // LDR(出力解像度)へ合成するマスク
		const uint32_t height{ view.GetOutputHeight() };

		// 選択マスク(R8_Unorm、クリア 0)。
		rhi::TextureDesc maskDesc{};
		maskDesc.width = width;
		maskDesc.height = height;
		maskDesc.format = rhi::TextureFormat::R8_Unorm;
		maskDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource
			| rhi::TextureUsage::UnorderedAccess; // VisBuffer 由来マスク CS が OR 書きする
		const RGTextureHandle maskTexture{ graph.CreateTexture(u8"SelectionMask", maskDesc) };

		// packet は MeshFeature が SelectionMask リストへ提出済み(graph フレームメモリ上の span を受け取る)。

		// ---- パス 1: マスク描画。 ----
		struct MaskPassData
		{
			RGTextureHandle mask{};
			Span<const DrawPacket> packets{};
		};
		const MaskPassData& maskPass{ graph.AddRasterPass<MaskPassData>(
			u8"SelectionMask",
			[&](RasterPassBuilder& builder, MaskPassData& passData)
			{
				passData.mask = builder.UseColorTarget(graph.CreateRTV(maskTexture), rhi::RenderTargetAction::Clear_Store);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _maskPipeline, viewConstantsVa = view.GetViewConstantsUnjittered()](
				const RenderGraphRegistry& /*registry*/, const MaskPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: メインビューの viewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		// ---- パス 1b: VisBuffer 由来のマスク(GPU 生成の植生)。ラスタ済みマスクへ OR 書き。 ----
		RGTextureHandle maskAfterVis{ maskPass.mask };
		if (useVisMask)
		{
			struct VisMaskPassData
			{
				RGTextureUAV mask{};
				RGTextureSRV visBuffer{};
				RGBufferReadAccess visibleList{};
			};
			using SelectionVisMaskConstants = generated::targets::windows_dx12::gSelectionVisCB;
			SelectionVisMaskConstants constants{};
			constants.instancesSrv = visMask->instancesSrv;
			constants.meshesSrv = visMask->meshesSrv;
			constants.maskWidth = width;
			constants.maskHeight = height;
			constants.visWidth = visMask->visWidth;
			constants.visHeight = visMask->visHeight;
			const uint32_t count{ (std::min)(static_cast<uint32_t>(visMask->selectedPickingIds.size()), 16u) };
			constants.selectedCount = count;
			for (uint32_t i = 0; i < count; ++i)
			{
				reinterpret_cast<uint32_t*>(&constants.selectedIds[0])[i] = visMask->selectedPickingIds[i];
			}
			(void)graph.AddComputePass<VisMaskPassData>(u8"SelectionMaskFromVisBuffer",
				[&](ComputePassBuilder& builder, VisMaskPassData& data)
				{
					data.mask = builder.ReadWrite(graph.CreateUAV(maskPass.mask));
					data.visBuffer = builder.Read(graph.CreateSRV(visMask->visBuffer), rhi::PipelineAccess::SrvCompute);
					data.visibleList = builder.Read(visMask->visibleList, rhi::PipelineAccess::SrvCompute);
				},
				[device = &_device, pipeline = _visMaskPipeline, constants, width, height](
					const RenderGraphRegistry& registry, const VisMaskPassData& data, rhi::CommandContext& ctx) mutable
				{
					constants.maskUav = registry.GetUavIndex(data.mask);
					constants.visBufferSrv = registry.GetSrvIndex(data.visBuffer);
					constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
				});
		}

		// ---- パス 2: エッジ検出 → LDR へ合成。 ----
		struct CompositePassData
		{
			RGTextureSRV mask{};
			RGTextureHandle output{};
		};
		const CompositePassData& composite{ graph.AddRasterPass<CompositePassData>(
			u8"SelectionOutline",
			[&](RasterPassBuilder& builder, CompositePassData& passData)
			{
				passData.mask = builder.Read(graph.CreateSRV(maskAfterVis));
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _compositePipeline.For(graph.GetTextureDesc(ldrColor).format), width, height](
				const RenderGraphRegistry& registry, const CompositePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gOutlineConstantsCB constants{};
				constants.maskIndex = registry.GetSrvIndex(passData.mask);
				constants.thicknessPx = kOutlineThicknessPx;
				constants.screenWidth = width;
				constants.screenHeight = height;
				std::memcpy(&constants.color, kOutlineColor, sizeof(kOutlineColor));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return composite.output;
	}
}
