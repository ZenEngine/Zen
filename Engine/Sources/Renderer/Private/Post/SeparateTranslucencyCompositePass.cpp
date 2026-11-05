#include "SeparateTranslucencyCompositePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/SeparateTranslucencyComposite.CsSeparateTranslucencyComposite.g.h>

namespace zen
{
	namespace separatetranslucencygen = generated::targets::windows_dx12;

	SeparateTranslucencyCompositePass::SeparateTranslucencyCompositePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.SeparateTranslucencyComposite", "CsSeparateTranslucencyComposite");
		desc.debugName = u8"SeparateTranslucencyCompositePipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	SeparateTranslucencyCompositePass::~SeparateTranslucencyCompositePass()
	{
	}

	RGTextureHandle SeparateTranslucencyCompositePass::AddPass(RenderGraph& graph, const RGTextureHandle sceneColor,
		const RGTextureHandle layer, const uint32_t width, const uint32_t height)
	{
		if (!layer.IsValid())
		{
			return sceneColor;
		}
		rhi::TextureDesc compositedDesc{};
		compositedDesc.width = width;
		compositedDesc.height = height;
		compositedDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		compositedDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle composited{ graph.CreateTexture(u8"SceneColorSeparateTranslucency", compositedDesc) };

		struct CompositePassData final
		{
			RGTextureSRV scene{};
			RGTextureSRV layer{};
			RGTextureUAV target{};
		};
		(void)graph.AddComputePass<CompositePassData>(
			u8"SeparateTranslucencyComposite",
			[&](ComputePassBuilder& builder, CompositePassData& passData)
			{
				passData.scene = builder.Read(graph.CreateSRV(sceneColor));
				passData.layer = builder.Read(graph.CreateSRV(layer));
				passData.target = builder.Write(graph.CreateUAV(composited));
			},
			[device = &_device, pipeline = _pipeline, width, height](
				const RenderGraphRegistry& registry, const CompositePassData& passData, rhi::CommandContext& commandContext)
			{
				separatetranslucencygen::gSeparateTranslucencyCompositeCB constants{};
				constants.sceneSrv = registry.GetSrvIndex(passData.scene);
				constants.layerSrv = registry.GetSrvIndex(passData.layer);
				constants.targetUav = registry.GetUavIndex(passData.target);
				constants.size[0] = width;
				constants.size[1] = height;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return composited;
	}
}
