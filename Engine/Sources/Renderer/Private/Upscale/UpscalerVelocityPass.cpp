#include <ZnRenderer/Upscale/UpscalerVelocityPass.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/UpscalerVelocity.CsUpscalerVelocity.g.h>

namespace zen
{
	namespace upscalergen = generated::targets::windows_dx12;

	UpscalerVelocityPass::UpscalerVelocityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.UpscalerVelocity", "CsUpscalerVelocity");
		desc.debugName = u8"UpscalerVelocityPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	UpscalerVelocityPass::~UpscalerVelocityPass()
	{
	}

	RGTextureHandle UpscalerVelocityPass::AddPass(RenderGraph& graph, const RGTextureHandle velocity,
		const RGTextureHandle sceneDepth, const RenderView& view)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };

		rhi::TextureDesc outDesc{};
		outDesc.width = width;
		outDesc.height = height;
		outDesc.format = rhi::TextureFormat::R16G16_Float;
		outDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle output{ graph.CreateTexture(u8"UpscalerVelocity", outDesc) };

		struct PassData final
		{
			RGTextureSRV velocity{};
			RGTextureSRV depth{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<PassData>(
			u8"Passes.UpscalerVelocity",
			[&](ComputePassBuilder& builder, PassData& passData)
			{
				passData.velocity = builder.Read(graph.CreateSRV(velocity));
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.Write(graph.CreateUAV(output));
			},
			[device = &_device, pipeline = _pipeline, viewConstantsVa = view.GetViewConstants(), width, height](
				const RenderGraphRegistry& registry, const PassData& passData, rhi::CommandContext& commandContext)
			{
				upscalergen::gUpscalerVelocityCB constants{};
				constants.velocityIndex = registry.GetSrvIndex(passData.velocity);
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.width = width;
				constants.height = height;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: invViewProjUnjittered/prevViewProj
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return output;
	}
}
