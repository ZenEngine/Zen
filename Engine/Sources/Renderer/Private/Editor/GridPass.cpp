#include "GridPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/Grid.PsGrid.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	GridPass::GridPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// フルスクリーンのグリッド PSO。深度ターゲットは持たず(深度は SRV 読み)、tonemap 後の LDR
		// シーンカラー(B8G8R8A8)へプリマルチプライドアルファで合成する(SkyRayMarching と同じブレンド式)。
		// tonemap 後に合成するのは意図的: HDR 段だと exposure×トーンマップで線が飽和して真っ白になる。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.Grid", "VsGrid");
		desc.pixelShader = shaders.GetBytecode("Passes.Grid", "PsGrid");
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
		desc.debugName = u8"GridPipeline";
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
	}

	GridPass::~GridPass()
	{
	}

	RGTextureHandle GridPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view, const GridSettings& settings)
	{
		// 正射影ビュー判定: viewToClip の w 行が -z 結合しない(列優先 m[11] == 0)= 正射影。
		// シェーダはこのとき per-pixel 原点+平行レイでグリッドを復元する(Top ビュー等)。
		const bool orthographic{ view.IsOrthographic() };

		struct GridPassData
		{
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const GridPassData& pass{ graph.AddRasterPass<GridPassData>(
			u8"Passes.Grid",
			[&](RasterPassBuilder& builder, GridPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline.For(graph.GetTextureDesc(sceneColor).format), viewConstantsVa = view.GetViewConstantsUnjittered(), settings,
				orthographic](
				const RenderGraphRegistry& registry, const GridPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。Grid.slang の GridPassConstants の生成ミラー。
				shadergen::gGridConstantsCB constants{};
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				constants.minorSpacing = settings.minorSpacing;
				constants.majorSpacing = settings.majorSpacing;
				constants.minorLineWidth = settings.minorLineWidth;
				constants.majorLineWidth = settings.majorLineWidth;
				constants.horizonFade = settings.horizonFade;
				constants.orthographic = orthographic ? 1.0f : 0.0f;
				std::memcpy(&constants.minorColor, settings.minorColor, sizeof(settings.minorColor));
				std::memcpy(&constants.majorColor, settings.majorColor, sizeof(settings.majorColor));
				std::memcpy(&constants.axisColorX, settings.axisColorX, sizeof(settings.axisColorX));
				std::memcpy(&constants.axisColorZ, settings.axisColorZ, sizeof(settings.axisColorZ));
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(viewProj/invViewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
