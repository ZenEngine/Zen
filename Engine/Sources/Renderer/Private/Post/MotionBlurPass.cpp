#include "MotionBlurPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/MotionBlur.CsMbVelocitySetup.g.h>

namespace zen
{
	namespace mbgen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kInvalidSrv{ 0xFFFFFFFFu };
	}

	MotionBlurPass::MotionBlurPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.MotionBlur", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_setupPipeline = makeComputePipeline("CsMbVelocitySetup", u8"MotionBlurSetupPipeline");
		_tileMaxPipeline = makeComputePipeline("CsMbTileMax", u8"MotionBlurTileMaxPipeline");
		_neighborMaxPipeline = makeComputePipeline("CsMbNeighborMax", u8"MotionBlurNeighborMaxPipeline");
		_reconstructPipeline = makeComputePipeline("CsMbReconstruct", u8"MotionBlurReconstructPipeline");
	}

	MotionBlurPass::~MotionBlurPass()
	{
	}

	RGTextureHandle MotionBlurPass::AddPasses(RenderGraph& graph, const MotionBlurInputs& inputs,
		const MotionBlurParams& settings, const RenderView& view, const bool debugView)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		if (width < 16 || height < 16 || !inputs.sceneColor.IsValid() || !inputs.sceneDepth.IsValid()
			|| !inputs.velocity.IsValid())
		{
			return inputs.sceneColor;
		}
		const uint32_t tileCountX{ (width + kTileSize - 1) / kTileSize };
		const uint32_t tileCountY{ (height + kTileSize - 1) / kTileSize };

		const auto makeDesc = [](uint32_t w, uint32_t h, rhi::TextureFormat format)
		{
			rhi::TextureDesc desc{};
			desc.width = w;
			desc.height = h;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return desc;
		};
		const RGTextureHandle velocityPx{ graph.CreateTexture(u8"MbVelocityPx", makeDesc(width, height, rhi::TextureFormat::R16G16B16A16_Float)) };
		const RGTextureHandle tile{ graph.CreateTexture(u8"MbTileMax", makeDesc(tileCountX, tileCountY, rhi::TextureFormat::R16G16_Float)) };
		const RGTextureHandle neighbor{ graph.CreateTexture(u8"MbNeighborMax", makeDesc(tileCountX, tileCountY, rhi::TextureFormat::R16G16_Float)) };
		const RGTextureHandle output{ graph.CreateTexture(u8"SceneColorMotionBlur", makeDesc(width, height, rhi::TextureFormat::R16G16B16A16_Float)) };

		mbgen::gMbCB base{};
		base.width = width;
		base.height = height;
		base.tileCountX = tileCountX;
		base.tileCountY = tileCountY;
		base.sampleCount = (std::clamp)(settings.sampleCount, 4u, 64u) & ~1u;
		base.shutterScale = (std::clamp)(settings.shutterFraction, 0.0f, 2.0f) * (std::clamp)(settings.amount, 0.0f, 1.0f); // amount = 速度の倍率(0 = ブラーなし)
		// タイル ≥ 最大半径が NeighborMax の前提(半径がタイルを越えると隣の隣の速度を取りこぼす)。
		base.maxRadius = (std::clamp)(settings.maxRadiusPixels, 1.0f, static_cast<float>(kTileSize));
		base.cameraNear = view.GetNearPlane();
		base.debugView = debugView ? 1.0f : 0.0f;
		base.colorSrv = base.depthSrv = base.velocitySrv = base.velocityPxUav = base.velocityPxSrv = kInvalidSrv;
		base.tileUav = base.tileSrv = base.neighborUav = base.outputUav = kInvalidSrv;

		struct PassData final
		{
			RGTextureSRV srv0{};
			RGTextureSRV srv1{};
			RGTextureSRV srv2{};
			RGTextureUAV uav0{};
		};

		// ---- 1. Setup(b1 = PerView: カメラ再投影)----
		(void)graph.AddComputePass<PassData>(u8"MotionBlurSetup",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(inputs.sceneDepth));
				data.srv1 = builder.Read(graph.CreateSRV(inputs.velocity));
				data.uav0 = builder.Write(graph.CreateUAV(velocityPx));
			},
			[device = &_device, pipeline = _setupPipeline, base, viewConstantsVa = view.GetViewConstants(), width, height](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				mbgen::gMbCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.srv0);
				constants.velocitySrv = registry.GetSrvIndex(data.srv1);
				constants.velocityPxUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		// ---- 2. TileMax(group = tile 20×20)----
		(void)graph.AddComputePass<PassData>(u8"MotionBlurTileMax",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(velocityPx));
				data.uav0 = builder.Write(graph.CreateUAV(tile));
			},
			[device = &_device, pipeline = _tileMaxPipeline, base, tileCountX, tileCountY](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				mbgen::gMbCB constants{ base };
				constants.velocityPxSrv = registry.GetSrvIndex(data.srv0);
				constants.tileUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(tileCountX, tileCountY, 1);
			});

		// ---- 3. NeighborMax ----
		(void)graph.AddComputePass<PassData>(u8"MotionBlurNeighborMax",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(tile));
				data.uav0 = builder.Write(graph.CreateUAV(neighbor));
			},
			[device = &_device, pipeline = _neighborMaxPipeline, base, tileCountX, tileCountY](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				mbgen::gMbCB constants{ base };
				constants.tileSrv = registry.GetSrvIndex(data.srv0);
				constants.neighborUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((tileCountX + 7) / 8, (tileCountY + 7) / 8, 1);
			});

		// ---- 4. Reconstruct ----
		(void)graph.AddComputePass<PassData>(u8"MotionBlurReconstruct",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(inputs.sceneColor));
				data.srv1 = builder.Read(graph.CreateSRV(velocityPx));
				data.srv2 = builder.Read(graph.CreateSRV(neighbor));
				data.uav0 = builder.Write(graph.CreateUAV(output));
			},
			[device = &_device, pipeline = _reconstructPipeline, base, width, height](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				mbgen::gMbCB constants{ base };
				constants.colorSrv = registry.GetSrvIndex(data.srv0);
				constants.velocityPxSrv = registry.GetSrvIndex(data.srv1);
				constants.tileSrv = registry.GetSrvIndex(data.srv2);
				constants.outputUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return output;
	}
}
