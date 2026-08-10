#include "WireframePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	WireframePass::WireframePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// ソリッド深度プリパス PSO(色なし)。reverse-Z Greater・書き込みあり。ピッキングの
		// ID ラスタ(depth EQUAL)と同条件になるようカリング無し。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.Wireframe", "VsWireframe");
			desc.pixelShader = shaders.GetBytecode("Passes.Wireframe", "PsWireframeDepth");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
			desc.numColorTargets = 0;
			desc.depthFormat = rhi::TextureFormat::D32_Float;
			desc.debugName = u8"WireframeDepthPipeline";
			_depthPipeline = psoCache.GetOrCreate(desc);
		}

		// 線描画 PSO(raster.wireframe=RHI の fillmode 切替)。カリング無し。プリパスのソリッド深度に
		// GreaterEqual(同一 VS = 同一深度なので表面の線が通る)=裏側の線は面に隠される(隠線除去)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.Wireframe", "VsWireframe");
			desc.pixelShader = shaders.GetBytecode("Passes.Wireframe", "PsWireframe");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.raster.wireframe = true;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = false;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual; // reverse-Z(プリパス深度と同値で通す)
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
			desc.depthFormat = rhi::TextureFormat::D32_Float;
			desc.debugName = u8"WireframePipeline";
			_pipeline = psoCache.GetOrCreate(desc);
		}
	}

	WireframePass::~WireframePass()
	{
	}

	WireframeOutput WireframePass::AddPass(RenderGraph& graph, Span<const DrawPacket> packets,
		RenderView& view)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		colorDesc.clearColor[0] = 0.03f; // 暗背景(線が読める表示値)
		colorDesc.clearColor[1] = 0.035f;
		colorDesc.clearColor[2] = 0.045f;
		colorDesc.clearColor[3] = 1.0f;
		const RGTextureHandle wireColor{ graph.CreateTexture(u8"WireframeColor", colorDesc) };

		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil;
		depthDesc.clearDepth = 0.0f; // reverse-Z: far=0 クリア
		const RGTextureHandle wireDepth{ graph.CreateTexture(u8"WireframeDepth", depthDesc) };

		struct WireframePassData
		{
			RGTextureHandle output{};
			Span<const DrawPacket> packets{};
		};

		// ---- パス 1: ソリッド深度プリパス(隠線除去とピッキングの土台)。 ----
		const WireframePassData& depthPass{ graph.AddRasterPass<WireframePassData>(
			u8"Passes.WireframeDepth",
			[&](RasterPassBuilder& builder, WireframePassData& passData)
			{
				passData.output = builder.UseDepthTarget(graph.CreateDSV(wireDepth),
					rhi::DepthStencilTargetAction::Clear_Store, 0.0f); // reverse-Z: far=0 クリア
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _depthPipeline, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& /*registry*/, const WireframePassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: viewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		// ---- パス 2: 線描画(プリパス深度に GreaterEqual)。 ----
		const WireframePassData& wirePass{ graph.AddRasterPass<WireframePassData>(
			u8"Passes.Wireframe",
			[&](RasterPassBuilder& builder, WireframePassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(wireColor), rhi::RenderTargetAction::Clear_Store);
				(void)builder.UseDepthTarget(graph.CreateDSV(depthPass.output), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _pipeline, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& /*registry*/, const WireframePassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: viewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		return WireframeOutput{ .color = wirePass.output, .depth = depthPass.output };
	}
}
