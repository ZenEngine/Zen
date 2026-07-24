#include "TaaPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/TaaResolve.CsTaaResolve.g.h>
#include <cstdint>

namespace zen
{
	namespace taagen = generated::targets::windows_dx12;

	TaaPass::TaaPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.TaaResolve", "CsTaaResolve");
		desc.debugName = u8"TaaResolvePipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	TaaPass::~TaaPass()
	{
	}

	RGTextureHandle TaaPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RGTextureHandle velocity, RenderView& view, HistoryTexture& viewHistory)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// 履歴(ping-pong)。cur は resolve が全画素上書きし、そのまま次段のシーンカラーになる。
		// steadyAccess は既定 SrvPixel: cur は最終的に Tonemap(pixel SRV)で読まれて終わるため、
		// 翌フレーム prev として import する際の before 状態と一致する(VolumetricClouds と同じ規約)。
		rhi::TextureDesc historyDesc{};
		historyDesc.width = width;
		historyDesc.height = height;
		historyDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		historyDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		HistoryTexture& history{ viewHistory }; // view 状態(ViewportId 対応。RenderViewState)が所有
		const HistoryTextureHandles handles{ history.Import(graph, historyDesc, view.FrameIndex()) };

		struct TaaPassData
		{
			RGTextureSRV sceneColor{};
			RGTextureSRV depth{};
			RGTextureSRV velocity{};
			RGTextureSRV historyPrev{};
			RGTextureUAV historyCur{};
		};
		(void)graph.AddComputePass<TaaPassData>(
			u8"Passes.TaaResolve",
			[&](ComputePassBuilder& builder, TaaPassData& passData)
			{
				passData.sceneColor = builder.Read(graph.CreateSRV(sceneColor));
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.velocity = builder.Read(graph.CreateSRV(velocity));
				if (handles.valid)
				{
					passData.historyPrev = builder.Read(graph.CreateSRV(handles.prev));
				}
				passData.historyCur = builder.Write(graph.CreateUAV(handles.cur));
			},
			[device = &_device, pipeline = _pipeline, viewConstantsVa = view.ViewConstants(),
				historyValid = handles.valid, width, height, settings = _settings](
				const RenderGraphRegistry& registry, const TaaPassData& passData, rhi::CommandContext& commandContext)
			{
				taagen::gTaaCB constants{};
				constants.sceneColorIndex = registry.GetSrvIndex(passData.sceneColor);
				constants.historyIndex = historyValid
					? registry.GetSrvIndex(passData.historyPrev) : 0u;
				constants.velocityIndex = registry.GetSrvIndex(passData.velocity);
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.outputUavIndex = registry.GetUavIndex(passData.historyCur);
				constants.historyValid = historyValid ? 1u : 0u;
				constants.width = width;
				constants.height = height;
				constants.blendFactor = settings.blendFactor;
				constants.clipGamma = settings.clipGamma;
				commandContext.SetPipeline(pipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: invViewProj/prevViewProj/jitter
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return handles.cur;
	}
}
