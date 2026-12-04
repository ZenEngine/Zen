#include "HairCompositePass.h"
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
#include <Passes/HairComposite.PsHairCompositeColor.g.h>

namespace zen
{
	namespace hairgen = generated::targets::windows_dx12;

	HairMotion MakeHairMotion(const RenderView& view, const Matrix44f& localToWorld, const Matrix44f& prevLocalToWorld)
	{
		// ラスタはジッタ入りの viewProj で描く。現フレームの位置はジッタ無しへ直し、前フレームへは
		// 「ワールド → ローカル → 前フレームのワールド → 前フレームのクリップ(ジッタ無し)」で戻す。
		const Matrix44f clipToWorld{ view.GetViewProj().InverseFast() };
		HairMotion motion{};
		motion.clipToCurClip = view.GetUnjitteredViewProj() * clipToWorld;
		motion.clipToPrevClip = view.GetPrevViewProj() * prevLocalToWorld * localToWorld.InverseFast() * clipToWorld;
		return motion;
	}

	HairCompositePass::HairCompositePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// 色: SceneColor = SceneColor × 透過率 + 髪の色(α 乗算済み)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.HairComposite", "VsHairComposite");
			desc.pixelShader = shaders.GetBytecode("Passes.HairComposite", "PsHairCompositeColor");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = kSceneColorHdrFormat;
			desc.blend[0].blendEnable = true;
			desc.blend[0].srcColor = rhi::BlendFactor::One;
			desc.blend[0].dstColor = rhi::BlendFactor::SrcAlpha;
			desc.blend[0].colorOp = rhi::BlendOp::Add;
			desc.blend[0].srcAlpha = rhi::BlendFactor::Zero;
			desc.blend[0].dstAlpha = rhi::BlendFactor::One;
			desc.blend[0].alphaOp = rhi::BlendOp::Add;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"HairCompositeColorPipeline";
			_colorPipeline = psoCache.GetOrCreate(desc);
		}
		// 深度: 色は書かず、SV_Depth だけ(比較は常に通す。ラスタが不透明より奥の断片を捨て済み)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.HairComposite", "VsHairComposite");
			desc.pixelShader = shaders.GetBytecode("Passes.HairComposite", "PsHairCompositeDepth");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Always;
			desc.numColorTargets = 0;
			desc.depthFormat = kGBufferDepthFormat;
			desc.debugName = u8"HairCompositeDepthPipeline";
			_depthPipeline = psoCache.GetOrCreate(desc);
		}
		// 速度: 髪の深度のある画素だけ上書きする。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.HairComposite", "VsHairComposite");
			desc.pixelShader = shaders.GetBytecode("Passes.HairComposite", "PsHairCompositeVelocity");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R16G16_Float;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"HairCompositeVelocityPipeline";
			_velocityPipeline = psoCache.GetOrCreate(desc);
		}
	}

	HairCompositePass::~HairCompositePass()
	{
	}

	void HairCompositePass::AddColor(RenderGraph& graph, const RGTextureHandle hairColor, const RGTextureHandle sceneColor)
	{
		struct PassData
		{
			RGTextureSRV hairColor{};
		};
		(void)graph.AddRasterPass<PassData>(u8"Hair.CompositeColor",
			[&](RasterPassBuilder& builder, PassData& data)
			{
				data.hairColor = builder.Read(graph.CreateSRV(hairColor), rhi::PipelineAccess::SrvPixel);
				(void)builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _colorPipeline](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& commandContext)
			{
				hairgen::gHairCompositeCB constants{};
				constants.colorSrv = registry.GetSrvIndex(data.hairColor);
				constants.depthSrv = rhi::InvalidBindlessIndex;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			});
	}

	void HairCompositePass::AddDepth(RenderGraph& graph, const RenderView& view, const RGTextureHandle hairDepth,
		const RGTextureHandle sceneDepth)
	{
		const HairDepthLinearize linearize{ MakeHairDepthLinearize(view) };
		struct PassData
		{
			RGTextureSRV hairDepth{};
		};
		(void)graph.AddRasterPass<PassData>(u8"Hair.CompositeDepth",
			[&](RasterPassBuilder& builder, PassData& data)
			{
				data.hairDepth = builder.Read(graph.CreateSRV(hairDepth), rhi::PipelineAccess::SrvPixel);
				(void)builder.UseDepthTarget(graph.CreateDSV(sceneDepth), rhi::DepthStencilTargetAction::Load_Store, 0.0f, /*readOnly=*/false);
			},
			[device = &_device, pipeline = _depthPipeline, linearize](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& commandContext)
			{
				hairgen::gHairCompositeCB constants{};
				constants.colorSrv = rhi::InvalidBindlessIndex;
				constants.depthSrv = registry.GetSrvIndex(data.hairDepth);
				constants.depthLinearizeMul = linearize.mul;
				constants.depthLinearizeAdd = linearize.add;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			});
	}

	void HairCompositePass::AddVelocity(RenderGraph& graph, const RenderView& view, const RGTextureHandle hairDepth,
		const RGTextureHandle velocity, const HairMotion& motion)
	{
		const HairDepthLinearize linearize{ MakeHairDepthLinearize(view) };
		struct PassData
		{
			RGTextureSRV hairDepth{};
			HairMotion motion{}; // 実行ラムダへは運ばない(キャプチャの上限)。パスのデータとして持つ
			float invWidth{ 0.0f };
			float invHeight{ 0.0f };
		};
		(void)graph.AddRasterPass<PassData>(u8"Hair.CompositeVelocity",
			[&](RasterPassBuilder& builder, PassData& data)
			{
				data.hairDepth = builder.Read(graph.CreateSRV(hairDepth), rhi::PipelineAccess::SrvPixel);
				data.motion = motion;
				data.invWidth = 1.0f / static_cast<float>(view.GetWidth());
				data.invHeight = 1.0f / static_cast<float>(view.GetHeight());
				(void)builder.UseColorTarget(graph.CreateRTV(velocity), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _velocityPipeline, linearize](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& commandContext)
			{
				hairgen::gHairCompositeCB constants{};
				constants.clipToCurClip = data.motion.clipToCurClip;
				constants.clipToPrevClip = data.motion.clipToPrevClip;
				constants.colorSrv = rhi::InvalidBindlessIndex;
				constants.depthSrv = registry.GetSrvIndex(data.hairDepth);
				constants.depthLinearizeMul = linearize.mul;
				constants.depthLinearizeAdd = linearize.add;
				constants.invWidth = data.invWidth;
				constants.invHeight = data.invHeight;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			});
	}
}
