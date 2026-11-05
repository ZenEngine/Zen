#include "MeshStatsPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/MeshStats.PsMeshStats.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	MeshStatsPass::MeshStatsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// フルスクリーンの統計印字 PSO。深度無し・tonemap 後の LDR(B8G8R8A8)へ
		// プリマルチプライドアルファで合成する(Grid と同じブレンド式)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.MeshStats", "VsMeshStats");
		desc.pixelShader = shaders.GetBytecode("Passes.MeshStats", "PsMeshStats");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::One;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"MeshStatsPipeline";
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
	}

	MeshStatsPass::~MeshStatsPass()
	{
	}

	RGTextureHandle MeshStatsPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		const uint32_t triangleCount, const uint32_t vertexCount, const uint32_t uvChannelCount)
	{
		struct MeshStatsPassData
		{
			RGTextureHandle output{};
		};
		const MeshStatsPassData& pass{ graph.AddRasterPass<MeshStatsPassData>(
			u8"Passes.MeshStats",
			[&](RasterPassBuilder& builder, MeshStatsPassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline.For(graph.GetTextureDesc(ldrColor).format), triangleCount, vertexCount, uvChannelCount](
				const RenderGraphRegistry&, const MeshStatsPassData&, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。MeshStats.slang の MeshStatsPassConstants の生成ミラー。
				shadergen::gMeshStatsConstantsCB constants{};
				constants.triangleCount = triangleCount;
				constants.vertexCount = vertexCount;
				constants.uvChannelCount = uvChannelCount;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
