#include "FxaaPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/Fxaa.PsFxaa.g.h>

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
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)

		desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		desc.debugName = u8"FxaaHdrPipeline";
		_hdrPipeline = psoCache.GetOrCreate(desc);
	}

	FxaaPass::~FxaaPass()
	{
	}

	RGTextureHandle FxaaPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		uint32_t width, uint32_t height)
	{
		// 出力は入力と同じ形式(FinalColor の 8 / 10 bit)。
		const rhi::TextureFormat format{ graph.GetTextureDesc(ldrColor).format };
		return AddPassInternal(graph, ldrColor, width, height, format, _pipeline.For(format), 0.0f);
	}

	RGTextureHandle FxaaPass::AddPassHdr(RenderGraph& graph, RGTextureHandle hdrColor,
		uint32_t width, uint32_t height, const float paperWhiteNits)
	{
		// 表示リニアは 1.0 = 100 nits。紙白を 1.0 にする倍率 = 100 / 紙白。
		const float lumaScale{ 100.0f / (paperWhiteNits > 1.0f ? paperWhiteNits : 1.0f) };
		return AddPassInternal(graph, hdrColor, width, height, rhi::TextureFormat::R16G16B16A16_Float, _hdrPipeline, lumaScale);
	}

	RGTextureHandle FxaaPass::AddPassInternal(RenderGraph& graph, RGTextureHandle ldrColor, uint32_t width, uint32_t height,
		const rhi::TextureFormat format, const rhi::PipelineHandle pipelineHandle, const float hdrLumaScale)
	{
		rhi::TextureDesc outDesc{};
		outDesc.width = width;
		outDesc.height = height;
		outDesc.format = format;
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
			[device = &_device, pipeline = pipelineHandle, width, height, hdrLumaScale](
				const RenderGraphRegistry& registry, const FxaaPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。Fxaa.slang の FxaaPassConstants の生成ミラー。
				shadergen::gFxaaConstantsCB constants{};
				constants.colorIndex = registry.GetSrvIndex(passData.source);
				constants.texelSizeX = 1.0f / static_cast<float>(width);
				constants.texelSizeY = 1.0f / static_cast<float>(height);
				constants.hdrLumaScale = hdrLumaScale;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
