#include "FxaaPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/Fxaa.PsFxaa.g.h>
#include <cstdint>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	FxaaPass::FxaaPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// フルスクリーンの FXAA PSO。深度・ブレンド無し(LDR → LDR の変換のみ)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("ZnShaders.PostProcess.Fxaa", "VsFxaa");
		desc.pixelShader = shaders.GetBytecode("ZnShaders.PostProcess.Fxaa", "PsFxaa");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"FxaaPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	FxaaPass::~FxaaPass()
	{
	}

	RGTextureHandle FxaaPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		uint32_t width, uint32_t height)
	{
		rhi::TextureDesc outDesc{};
		outDesc.width = width;
		outDesc.height = height;
		outDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		outDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle aaColor{ graph.CreateTexture(u8"FxaaColor", outDesc) };

		struct FxaaPassData
		{
			RGTextureSRV source{};
			RGTextureHandle output{};
		};
		const FxaaPassData& pass{ graph.AddRasterPass<FxaaPassData>(
			u8"Fxaa",
			[&](RasterPassBuilder& builder, FxaaPassData& passData)
			{
				passData.source = builder.Read(graph.CreateSRV(ldrColor));
				passData.output = builder.UseColorTarget(graph.CreateRTV(aaColor), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline = _pipeline, width, height](
				const RenderGraphRegistry& registry, const FxaaPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。Fxaa.slang の FxaaPassConstants の生成ミラー。
				shadergen::gFxaaConstantsCB constants{};
				constants.colorIndex = registry.GetSrvIndex(passData.source);
				constants.texelSizeX = 1.0f / static_cast<float>(width);
				constants.texelSizeY = 1.0f / static_cast<float>(height);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
