#include "TaaPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/TaaResolve.CsTaaResolve.g.h>

namespace zen
{
	namespace taagen = generated::targets::windows_dx12;

	TaaPass::TaaPass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.TaaResolve", "CsTaaResolve");
		desc.debugName = u8"TaaResolvePipeline";
		_pipeline = device.CreateComputePipeline(desc);
	}

	TaaPass::~TaaPass()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	RGTextureHandle TaaPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RGTextureHandle velocity, RenderView& view)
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
		HistoryTexture& history{ _histories.try_emplace(view.ViewId(), _device, u8"TaaHistory").first->second };
		const HistoryTextureHandles handles{ history.Import(graph, historyDesc, view.FrameIndex()) };

		struct TaaPassData
		{
			RGTextureHandle sceneColor{};
			RGTextureHandle depth{};
			RGTextureHandle velocity{};
			RGTextureHandle historyPrev{};
			RGTextureHandle historyCur{};
		};
		const TaaPassData& pass{ graph.AddComputePass<TaaPassData>(
			u8"Passes.TaaResolve",
			[&](RenderGraphBuilder& builder, TaaPassData& passData)
			{
				passData.sceneColor = builder.Read(sceneColor, rhi::PipelineAccess::SrvCompute);
				passData.depth = builder.Read(sceneDepth, rhi::PipelineAccess::SrvCompute);
				passData.velocity = builder.Read(velocity, rhi::PipelineAccess::SrvCompute);
				if (handles.valid)
				{
					passData.historyPrev = builder.Read(handles.prev, rhi::PipelineAccess::SrvCompute);
				}
				passData.historyCur = builder.Write(handles.cur, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _pipeline, viewConstantsVa = view.ViewConstants(),
				historyValid = handles.valid, width, height, settings = _settings](
				const RenderGraphRegistry& registry, const TaaPassData& passData, rhi::CommandContext& commandContext)
			{
				taagen::gTaaCB constants{};
				constants.sceneColorIndex = device->GetSrvIndex(registry.GetTexture(passData.sceneColor));
				constants.historyIndex = historyValid
					? device->GetSrvIndex(registry.GetTexture(passData.historyPrev)) : 0u;
				constants.velocityIndex = device->GetSrvIndex(registry.GetTexture(passData.velocity));
				constants.depthIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.historyCur));
				constants.historyValid = historyValid ? 1u : 0u;
				constants.width = width;
				constants.height = height;
				constants.blendFactor = settings.blendFactor;
				constants.clipGamma = settings.clipGamma;
				commandContext.SetPipeline(pipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: invViewProj/prevViewProj/jitter
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			}) };
		return pass.historyCur;
	}
}
