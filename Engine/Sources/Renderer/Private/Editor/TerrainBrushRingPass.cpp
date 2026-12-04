#include "TerrainBrushRingPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/TerrainEditSession.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/TerrainBrushRing.PsTerrainBrushRing.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	TerrainBrushRingPass::TerrainBrushRingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// 床グリッドと同じ: 深度は SRV 読み(深度ターゲットなし)、LDR(B8G8R8A8)へプリマルチプライドアルファ。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.TerrainBrushRing", "VsTerrainBrushRing");
		desc.pixelShader = shaders.GetBytecode("Passes.TerrainBrushRing", "PsTerrainBrushRing");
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
		desc.debugName = u8"TerrainBrushRingPipeline";
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
	}

	TerrainBrushRingPass::~TerrainBrushRingPass() = default;

	RGTextureHandle TerrainBrushRingPass::AddPass(RenderGraph& graph, const RGTextureHandle sceneColor, const RGTextureHandle sceneDepth,
		RenderView& view, const TerrainBrushPreview& preview, const TerrainWorldDataGpu& worldData)
	{
		shadergen::gRingCB constants{};
		constants.centerX = preview.centerX;
		constants.centerZ = preview.centerZ;
		constants.radius = preview.radius;
		constants.innerRadius = preview.innerRadius;
		constants.lineWidthPx = 1.6f;
		constants.fillAlpha = 0.10f;
		constants.heightTolerance = 0.25f;
		constants.color = Vector4f{ preview.color[0], preview.color[1], preview.color[2], preview.color[3] };
		constants.worldDataTableSrv = worldData.tableSrv;
		constants.worldDataSectorsX = worldData.sectorsX;
		constants.worldDataSectorsZ = worldData.sectorsZ;
		constants.worldDataLodCount = worldData.lodCount;
		constants.worldDataOriginX = worldData.originX;
		constants.worldDataOriginZ = worldData.originZ;
		constants.worldDataSectorSize = worldData.sectorSizeMeters;
		constants.worldDataSpacing = worldData.sampleSpacing;
		constants.worldDataHeightOffset = worldData.heightOffset;
		constants.worldDataHeightScale = worldData.heightScale;
		constants.worldDataNodeCount = worldData.nodeCount;

		struct RingPassData
		{
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const RingPassData& pass{ graph.AddRasterPass<RingPassData>(
			u8"Passes.TerrainBrushRing",
			[&](RasterPassBuilder& builder, RingPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline.For(graph.GetTextureDesc(sceneColor).format), viewConstantsVa = view.GetViewConstantsUnjittered(), constants](
				const RenderGraphRegistry& registry, const RingPassData& passData, rhi::CommandContext& commandContext) mutable
			{
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };
		return pass.output;
	}
}
