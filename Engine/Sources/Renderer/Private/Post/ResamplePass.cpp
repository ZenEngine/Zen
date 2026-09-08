#include "ResamplePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/Resample.PsResampleColor.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		struct ResamplePassData
		{
			RGTextureSRV source{};
			RGTextureHandle output{};
		};

		[[nodiscard]] rhi::GraphicsPipelineDesc MakeDesc(ShaderLibrary& shaders, const char* pixelEntry,
			const rhi::TextureFormat format, const char8_t* debugName)
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("ZnShaders.PostProcess.Resample", "VsResample");
			desc.pixelShader = shaders.GetBytecode("ZnShaders.PostProcess.Resample", pixelEntry);
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = format;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = debugName;
			return desc;
		}
	}

	ResamplePass::ResamplePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _shaders{ shaders }
		, _psoCache{ psoCache }
	{
		_depthPipeline = psoCache.GetOrCreate(MakeDesc(shaders, "PsResampleDepth", rhi::TextureFormat::R32_Float, u8"ResampleDepthPipeline"));
	}

	ResamplePass::~ResamplePass()
	{
	}

	rhi::PipelineHandle ResamplePass::ColorPipeline(const rhi::TextureFormat format)
	{
		for (uint32_t i{ 0 }; i < _colorPipelineCount; ++i)
		{
			if (_colorFormats[i] == format)
			{
				return _colorPipelines[i];
			}
		}
		ZEN_CHECK(_colorPipelineCount < 4);
		_colorFormats[_colorPipelineCount] = format;
		_colorPipelines[_colorPipelineCount] = _psoCache.GetOrCreate(MakeDesc(_shaders, "PsResampleColor", format, u8"ResampleColorPipeline"));
		return _colorPipelines[_colorPipelineCount++];
	}

	RGTextureHandle ResamplePass::AddColorPass(RenderGraph& graph, const RGTextureHandle source, const rhi::TextureFormat format,
		const uint32_t outputWidth, const uint32_t outputHeight)
	{
		rhi::TextureDesc outDesc{};
		outDesc.width = outputWidth;
		outDesc.height = outputHeight;
		outDesc.format = format;
		outDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle output{ graph.CreateTexture(u8"ResampledColor", outDesc) };
		const rhi::PipelineHandle pipeline{ ColorPipeline(format) };

		const ResamplePassData& pass{ graph.AddRasterPass<ResamplePassData>(
			u8"ResampleColor",
			[&](RasterPassBuilder& builder, ResamplePassData& passData)
			{
				passData.source = builder.Read(graph.CreateSRV(source));
				passData.output = builder.UseColorTarget(graph.CreateRTV(output), rhi::RenderTargetAction::DontLoad_Store);
			},
			[device = &_device, pipeline, outputWidth, outputHeight](
				const RenderGraphRegistry& registry, const ResamplePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gResampleConstantsCB constants{};
				constants.sourceIndex = registry.GetSrvIndex(passData.source);
				constants.outputTexelSizeX = 1.0f / static_cast<float>(outputWidth);
				constants.outputTexelSizeY = 1.0f / static_cast<float>(outputHeight);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };
		return pass.output;
	}

	RGTextureHandle ResamplePass::AddDepthPass(RenderGraph& graph, const RGTextureHandle sourceDepth,
		const uint32_t outputWidth, const uint32_t outputHeight)
	{
		rhi::TextureDesc outDesc{};
		outDesc.width = outputWidth;
		outDesc.height = outputHeight;
		outDesc.format = rhi::TextureFormat::R32_Float;
		outDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle output{ graph.CreateTexture(u8"ResampledDepth", outDesc) };
		const rhi::PipelineHandle pipeline{ _depthPipeline };

		const ResamplePassData& pass{ graph.AddRasterPass<ResamplePassData>(
			u8"ResampleDepth",
			[&](RasterPassBuilder& builder, ResamplePassData& passData)
			{
				passData.source = builder.Read(graph.CreateSRV(sourceDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(output), rhi::RenderTargetAction::DontLoad_Store);
			},
			[device = &_device, pipeline, outputWidth, outputHeight](
				const RenderGraphRegistry& registry, const ResamplePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gResampleConstantsCB constants{};
				constants.sourceIndex = registry.GetSrvIndex(passData.source);
				constants.outputTexelSizeX = 1.0f / static_cast<float>(outputWidth);
				constants.outputTexelSizeY = 1.0f / static_cast<float>(outputHeight);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			}) };
		return pass.output;
	}
}
