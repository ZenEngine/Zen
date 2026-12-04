#include "EnvironmentBackgroundPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/EnvironmentBackground.PsEnvironmentBackgroundCube.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	EnvironmentBackgroundPass::EnvironmentBackgroundPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// HDR シーンカラー(RGBA16F)への直書き。深度は SRV 読み+discard なのでブレンド不要。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.EnvironmentBackground", "VsEnvironmentBackground");
		desc.pixelShader = shaders.GetBytecode("Passes.EnvironmentBackground", "PsEnvironmentBackgroundCube");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"EnvironmentBackgroundPipeline";
		_pipeline = psoCache.GetOrCreate(desc);

		// 無地チェッカーボード版(PS 差し替えのみ)。
		desc.pixelShader = shaders.GetBytecode("Passes.EnvironmentBackground", "PsEnvironmentBackgroundChecker");
		desc.debugName = u8"EnvironmentBackgroundCheckerPipeline";
		_checkerPipeline = psoCache.GetOrCreate(desc);
	}

	EnvironmentBackgroundPass::~EnvironmentBackgroundPass()
	{
	}

	RGTextureHandle EnvironmentBackgroundPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, const uint32_t cubeSrv, RenderView& view,
		const float rotationYaw, const float intensity, const float blurMip)
	{
		return AddPassInternal(graph, sceneColor, sceneDepth, cubeSrv, view, _pipeline, u8"EnvironmentBackground",
			rotationYaw, intensity, blurMip);
	}

	RGTextureHandle EnvironmentBackgroundPass::AddCheckerPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view)
	{
		// チェッカー PS はキューブを読まない(equirectSrvIndex は未使用のまま渡る)。
		return AddPassInternal(graph, sceneColor, sceneDepth, rhi::InvalidBindlessIndex, view,
			_checkerPipeline, u8"EnvironmentBackgroundChecker", 0.0f, 1.0f, 0.0f);
	}

	RGTextureHandle EnvironmentBackgroundPass::AddPassInternal(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, const uint32_t cubeSrv, RenderView& view, const rhi::PipelineHandle pipeline,
		const char8_t* passName, const float rotationYaw, const float intensity, const float blurMip)
	{
		struct EnvBackgroundPassData
		{
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const EnvBackgroundPassData& pass{ graph.AddRasterPass<EnvBackgroundPassData>(
			passName,
			[&](RasterPassBuilder& builder, EnvBackgroundPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline, viewConstantsVa = view.GetViewConstants(), cubeSrv, rotationYaw, intensity, blurMip](
				const RenderGraphRegistry& registry, const EnvBackgroundPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。EnvironmentBackground.slang の EnvironmentBackgroundPassConstants の生成ミラー。
				shadergen::gEnvBackgroundCB constants{};
				constants.equirectSrvIndex = cubeSrv; // 欄名は歴史的(キューブ SRV を運ぶ)
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				constants.intensity = intensity;
				constants.rotationYaw = rotationYaw;
				constants.blurMip = blurMip;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
