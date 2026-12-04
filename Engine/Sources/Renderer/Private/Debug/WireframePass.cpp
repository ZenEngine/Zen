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
		// 線描画 PSO(raster.wireframe=RHI の fillmode 切替)。カリング無し・深度テストなし=透視型
		// (DCC の素のワイヤ表示と同じく、面に隠れる線も描く。隠線除去はしない)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.Wireframe", "VsWireframe");
			desc.pixelShader = shaders.GetBytecode("Passes.Wireframe", "PsWireframe");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.raster.wireframe = true;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
			desc.depthFormat = rhi::TextureFormat::Undefined;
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
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };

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

		struct WireframePassData
		{
			RGTextureHandle output{};
			Span<const DrawPacket> packets{};
		};

		// ---- 線描画(深度テストなし=透視型)。ピッキングは PickingPass のラインラスタ版が自前で行う。 ----
		const WireframePassData& wirePass{ graph.AddRasterPass<WireframePassData>(
			u8"Passes.Wireframe",
			[&](RasterPassBuilder& builder, WireframePassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(wireColor), rhi::RenderTargetAction::Clear_Store);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _pipeline, viewConstantsVa = view.GetViewConstants()](
				const RenderGraphRegistry& /*registry*/, const WireframePassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: viewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		return WireframeOutput{ .color = wirePass.output };
	}
}
