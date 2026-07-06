#include "HistoryDebugPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
// パス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <ZnShaders/PostProcess/HistoryDebug.CsHistoryDebug.g.h>

namespace zen
{
	HistoryDebugPass::HistoryDebugPass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.HistoryDebug", "CsHistoryDebug");
		desc.debugName = u8"HistoryDebugPipeline";
		_pipeline = device.CreateComputePipeline(desc);
	}

	HistoryDebugPass::~HistoryDebugPass()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	RGTextureHandle HistoryDebugPass::AddPass(RenderGraph& graph, const RenderView& view,
		RGTextureHandle sceneColor, RGTextureHandle sceneDepth, int32_t mode)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		if (width == 0 || height == 0)
		{
			return sceneColor;
		}

		// ビューごとの履歴を取得(初回は生成)。Composite がピクセルで読むので steadyAccess=SrvPixel。
		HistoryTexture& history{ _histories.try_emplace(view.ViewId(),
			_device, u8"HistoryDebug", rhi::PipelineAccess::SrvPixel).first->second };

		// B8G8R8A8 は typed UAV 不可のため R8G8B8A8_Unorm を使う。リサイズは Import が検出して作り直す。
		rhi::TextureDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const HistoryTextureHandles hist{ history.Import(graph, desc, view.FrameIndex()) };

		struct HistoryDebugPassData
		{
			RGTextureHandle scene{};
			RGTextureHandle depth{};
			RGTextureHandle prev{};
			RGTextureHandle output{};
		};
		const HistoryDebugPassData& pass{ graph.AddComputePass<HistoryDebugPassData>(
			u8"HistoryDebug",
			[&](RenderGraphBuilder& builder, HistoryDebugPassData& passData)
			{
				passData.scene = builder.Read(sceneColor, rhi::PipelineAccess::SrvCompute);
				passData.depth = builder.Read(sceneDepth, rhi::PipelineAccess::SrvCompute);
				if (hist.valid)
				{
					passData.prev = builder.Read(hist.prev, rhi::PipelineAccess::SrvCompute);
				}
				passData.output = builder.Write(hist.cur, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _pipeline, mode, width, height,
				historyValid = hist.valid, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& registry, const HistoryDebugPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gHistoryDebugConstantsCB constants{};
				constants.sceneColorIndex = device->GetSrvIndex(registry.GetTexture(passData.scene));
				constants.prevIndex = historyValid
					? device->GetSrvIndex(registry.GetTexture(passData.prev))
					: rhi::InvalidBindlessIndex;
				constants.depthIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.output));
				constants.blendFactor = 0.9f;
				constants.mode = static_cast<uint32_t>(mode);
				constants.historyValid = historyValid ? 1u : 0u;
				constants.width = width;
				constants.height = height;
				commandContext.SetPipeline(pipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: PerView(invViewProj/prevViewProj)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			}) };

		return pass.output;
	}
}
