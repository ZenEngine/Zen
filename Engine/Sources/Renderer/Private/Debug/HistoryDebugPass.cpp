#include "HistoryDebugPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
// パス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <ZnShaders/PostProcess/HistoryDebug.CsHistoryDebug.g.h>
#include <cstdint>

namespace zen
{
	HistoryDebugPass::HistoryDebugPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.HistoryDebug", "CsHistoryDebug");
		desc.debugName = u8"HistoryDebugPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	HistoryDebugPass::~HistoryDebugPass()
	{
	}

	RGTextureHandle HistoryDebugPass::AddPass(RenderGraph& graph, const RenderView& view,
		RGTextureHandle sceneColor, RGTextureHandle sceneDepth, int32_t mode, HistoryTexture& viewHistory)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		if (width == 0 || height == 0)
		{
			return sceneColor;
		}

		// 履歴(単一。パイプライン = 1 viewport 専属)。Composite がピクセルで読むので steadyAccess=SrvPixel。
		HistoryTexture& history{ viewHistory }; // view 状態(RenderViewState)が所有

		// B8G8R8A8 は typed UAV 不可のため R8G8B8A8_Unorm を使う。リサイズは Import が検出して作り直す。
		rhi::TextureDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const HistoryTextureHandles hist{ history.Import(graph, desc, view.FrameIndex()) };

		struct HistoryDebugPassData
		{
			RGTextureSRV scene{};
			RGTextureSRV depth{};
			RGTextureSRV prev{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<HistoryDebugPassData>(
			u8"HistoryDebug",
			[&](ComputePassBuilder& builder, HistoryDebugPassData& passData)
			{
				passData.scene = builder.Read(graph.CreateSRV(sceneColor));
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				if (hist.valid)
				{
					passData.prev = builder.Read(graph.CreateSRV(hist.prev));
				}
				passData.output = builder.Write(graph.CreateUAV(hist.cur));
			},
			[device = &_device, pipeline = _pipeline, mode, width, height,
				historyValid = hist.valid, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& registry, const HistoryDebugPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gHistoryDebugConstantsCB constants{};
				constants.sceneColorIndex = registry.GetSrvIndex(passData.scene);
				constants.prevIndex = historyValid
					? registry.GetSrvIndex(passData.prev)
					: rhi::InvalidBindlessIndex;
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.blendFactor = 0.9f;
				constants.mode = static_cast<uint32_t>(mode);
				constants.historyValid = historyValid ? 1u : 0u;
				constants.width = width;
				constants.height = height;
				commandContext.SetPipeline(pipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: PerView(invViewProj/prevViewProj)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		return hist.cur;
	}
}
