#include "HairThickPass.h"
#include "HairDepthLinearize.h"
#include "../Translucency/TranslucentPass.h" // kSceneColorHdrFormat
#include <ZnRenderer/Pipeline/SceneTextures.h> // kGBufferDepthFormat
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/HairThick.VsHairThick.g.h>

namespace zen
{
	namespace hairgen = generated::targets::windows_dx12;

	HairThickPass::HairThickPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makePipeline = [&](const char* pixelEntry, const bool velocity, const char8_t* name)
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.HairThick", "VsHairThick");
			desc.pixelShader = shaders.GetBytecode("Passes.HairThick", pixelEntry);
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual; // reverse-Z
			desc.numColorTargets = velocity ? 2u : 1u;
			desc.colorFormats[0] = kSceneColorHdrFormat;
			if (velocity)
			{
				desc.colorFormats[1] = rhi::TextureFormat::R16G16_Float;
			}
			desc.depthFormat = kGBufferDepthFormat;
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_pipeline = makePipeline("PsHairThick", false, u8"HairThickPipeline");
		_velocityPipeline = makePipeline("PsHairThickVelocity", true, u8"HairThickVelocityPipeline");
	}

	HairThickPass::~HairThickPass()
	{
	}

	void HairThickPass::AddPass(RenderGraph& graph, const RenderView& view, const RGBufferHandle segments, const uint32_t segmentCount,
		const RGBufferHandle colors, const RGTextureHandle sceneColor, const RGTextureHandle sceneDepth, const RGTextureHandle velocity,
		const float minWidth, const HairMotion& motion)
	{
		if (segmentCount == 0)
		{
			return;
		}
		const HairDepthLinearize linearize{ MakeHairDepthLinearize(view) };
		struct PassData
		{
			RGBufferReadAccess segments{};
			RGBufferReadAccess colors{};
			HairMotion motion{}; // 実行ラムダへは運ばない(キャプチャの上限)。パスのデータとして持つ
			float invWidth{ 0.0f };
			float invHeight{ 0.0f };
		};
		const bool writeVelocity{ velocity.IsValid() };
		(void)graph.AddRasterPass<PassData>(u8"Hair.Thick",
			[&](RasterPassBuilder& builder, PassData& data)
			{
				data.segments = builder.Read(segments, rhi::PipelineAccess::SrvNonPixel);
				if (colors.IsValid())
				{
					data.colors = builder.Read(colors, rhi::PipelineAccess::SrvNonPixel);
				}
				data.motion = motion;
				data.invWidth = 1.0f / static_cast<float>(view.GetWidth());
				data.invHeight = 1.0f / static_cast<float>(view.GetHeight());
				(void)builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
				if (writeVelocity)
				{
					(void)builder.UseColorTarget(graph.CreateRTV(velocity), rhi::RenderTargetAction::Load_Store);
				}
				(void)builder.UseDepthTarget(graph.CreateDSV(sceneDepth), rhi::DepthStencilTargetAction::Load_Store, 0.0f, /*readOnly=*/false);
			},
			[device = &_device, pipeline = writeVelocity ? _velocityPipeline : _pipeline, linearize, minWidth, segmentCount](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& commandContext)
			{
				hairgen::gHairThickCB constants{};
				constants.clipToCurClip = data.motion.clipToCurClip;
				constants.clipToPrevClip = data.motion.clipToPrevClip;
				constants.segmentsSrv = registry.GetSrvIndex(data.segments);
				constants.colorsSrv = data.colors.IsValid() ? registry.GetSrvIndex(data.colors) : rhi::InvalidBindlessIndex;
				constants.minWidth = minWidth;
				constants.invWidth = data.invWidth;
				constants.invHeight = data.invHeight;
				constants.depthLinearizeMul = linearize.mul;
				constants.depthLinearizeAdd = linearize.add;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(segmentCount * 6u, 1, 0, 0);
			});
	}
}
