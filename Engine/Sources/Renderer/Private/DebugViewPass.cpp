#include "DebugViewPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/DebugView.PsDebugView.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	DebugViewPass::DebugViewPass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// フルスクリーンの可視化 PSO。深度・ブレンド無し(選択バッファ → 表示用 LDR の変換のみ)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.DebugView", "VsDebugView");
		desc.pixelShader = shaders.GetBytecode("Passes.DebugView", "PsDebugView");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"DebugViewPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);
	}

	DebugViewPass::~DebugViewPass()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	RGTextureHandle DebugViewPass::AddPass(RenderGraph& graph, const DebugViewInputs& inputs,
		uint32_t width, uint32_t height, DebugViewMode mode, float exposure, float nearPlane)
	{
		rhi::TextureDesc ldrDesc{};
		ldrDesc.width = width;
		ldrDesc.height = height;
		ldrDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		ldrDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle debugColor{ graph.CreateTexture(u8"DebugViewColor", ldrDesc) };

		struct DebugViewPassData
		{
			DebugViewInputs inputs{};
			RGTextureHandle output{};
		};
		const DebugViewPassData& pass{ graph.AddRasterPass<DebugViewPassData>(
			u8"Passes.DebugView",
			[&](RenderGraphBuilder& builder, DebugViewPassData& passData)
			{
				// 全対象を Read 宣言する(実際に表示するのは 1 枚だが、宣言による生存で
				// どのモードでも同じグラフ形状になり切り替えが単純になる)。
				passData.inputs.albedo = builder.Read(inputs.albedo, rhi::PipelineAccess::SrvPixel);
				passData.inputs.normal = builder.Read(inputs.normal, rhi::PipelineAccess::SrvPixel);
				passData.inputs.rm = builder.Read(inputs.rm, rhi::PipelineAccess::SrvPixel);
				passData.inputs.depth = builder.Read(inputs.depth, rhi::PipelineAccess::SrvPixel);
				passData.inputs.ssao = builder.Read(inputs.ssao, rhi::PipelineAccess::SrvPixel);
				passData.inputs.sceneColorHdr = builder.Read(inputs.sceneColorHdr, rhi::PipelineAccess::SrvPixel);
				passData.output = builder.UseColorTarget(debugColor, rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline = _pipeline, mode, exposure, nearPlane](
				const RenderGraphRegistry& registry, const DebugViewPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。DebugView.slang の DebugViewPassConstants の生成ミラー。
				shadergen::gDebugViewConstantsCB constants{};
				constants.mode = static_cast<uint32_t>(mode);
				constants.albedoIndex = device->GetSrvIndex(registry.GetTexture(passData.inputs.albedo));
				constants.normalIndex = device->GetSrvIndex(registry.GetTexture(passData.inputs.normal));
				constants.rmIndex = device->GetSrvIndex(registry.GetTexture(passData.inputs.rm));
				constants.depthIndex = device->GetSrvIndex(registry.GetTexture(passData.inputs.depth));
				constants.ssaoIndex = device->GetSrvIndex(registry.GetTexture(passData.inputs.ssao));
				constants.sceneColorIndex = device->GetSrvIndex(registry.GetTexture(passData.inputs.sceneColorHdr));
				constants.exposure = exposure;
				constants.nearPlane = nearPlane;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
