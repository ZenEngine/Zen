#include "DepthOfFieldPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstdint>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <Passes/DepthOfField.CsDofSetup.g.h>

namespace zen
{
	namespace dofgen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kDepthOfFieldPassTileSize{ 8 }; // 半解像度 px(DepthOfField.slang の kDofTileSize と一致)
		constexpr uint32_t kInvalidIndex{ 0xFFFFFFFFu };

		[[nodiscard]] rhi::TextureDesc MakeTextureDesc(uint32_t w, uint32_t h, rhi::TextureFormat format, rhi::TextureUsage usage)
		{
			rhi::TextureDesc desc{};
			desc.width = w;
			desc.height = h;
			desc.format = format;
			desc.usage = usage;
			return desc;
		}

		[[nodiscard]] rhi::BufferDesc MakeRawBufferDesc(uint64_t sizeInBytes, rhi::BufferUsage usage)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeInBytes;
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
	}

	DepthOfFieldPass::DepthOfFieldPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.DepthOfField", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_scatterClearPipeline = makeComputePipeline("CsDofScatterClear", u8"DofScatterClearPipeline");
		_setupPipeline = makeComputePipeline("CsDofSetup", u8"DofSetupPipeline");
		_tileMaxPipeline = makeComputePipeline("CsDofTileMax", u8"DofTileMaxPipeline");
		_tileDilatePipeline = makeComputePipeline("CsDofTileDilate", u8"DofTileDilatePipeline");
		_gatherPipeline = makeComputePipeline("CsDofGather", u8"DofGatherPipeline");
		_temporalPipeline = makeComputePipeline("CsDofTemporal", u8"DofTemporalPipeline");
		_compositePipeline = makeComputePipeline("CsDofComposite", u8"DofCompositePipeline");

		// 輝点スプライト: far/near の 2 枚へ加算(One + One)。深度なし・両面。
		rhi::GraphicsPipelineDesc scatter{};
		scatter.vertexShader = shaders.GetBytecode("Passes.DepthOfField", "VsDofScatter");
		scatter.pixelShader = shaders.GetBytecode("Passes.DepthOfField", "PsDofScatter");
		scatter.topology = rhi::PrimitiveTopology::TriangleList;
		scatter.raster.cullMode = rhi::CullMode::None;
		scatter.depthStencil.depthTestEnable = false;
		scatter.depthStencil.depthWriteEnable = false;
		scatter.numColorTargets = 2;
		for (uint32_t i{ 0 }; i < 2; ++i)
		{
			scatter.colorFormats[i] = rhi::TextureFormat::R16G16B16A16_Float;
			scatter.blend[i].blendEnable = true;
			scatter.blend[i].srcColor = rhi::BlendFactor::One;
			scatter.blend[i].dstColor = rhi::BlendFactor::One;
			scatter.blend[i].srcAlpha = rhi::BlendFactor::One;
			scatter.blend[i].dstAlpha = rhi::BlendFactor::One;
		}
		scatter.depthFormat = rhi::TextureFormat::Undefined;
		scatter.debugName = u8"DofScatterPipeline";
		_scatterPipeline = psoCache.GetOrCreate(scatter);
	}

	DepthOfFieldPass::~DepthOfFieldPass()
	{
	}

	float DepthOfFieldPass::ComputeCocScalePixels(const DepthOfFieldParams& settings, const uint32_t width) noexcept
	{
		const float f{ (std::max)(settings.focalLengthMm, 1.0f) };
		const float n{ (std::max)(settings.fStop, 0.5f) };
		const float sMm{ (std::max)(settings.focusDistance, 0.01f) * 1000.0f };
		const float sensor{ (std::max)(settings.sensorWidthMm, 1.0f) };
		const float denom{ (std::max)(sMm - f, 1.0f) };
		const float cocMmPerUnit{ (f * f / n) / denom }; // CoC(mm) = これ × (d−S)/d
		return cocMmPerUnit / sensor * static_cast<float>(width);
	}

	RGTextureHandle DepthOfFieldPass::AddPasses(RenderGraph& graph, const DepthOfFieldInputs& inputs,
		const DepthOfFieldParams& settings, const RenderView& view, const bool debugView)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		if (width < 16 || height < 16 || !inputs.sceneColor.IsValid() || !inputs.sceneDepth.IsValid())
		{
			return inputs.sceneColor;
		}
		const uint32_t halfWidth{ (std::max)(width / 2, 1u) };
		const uint32_t halfHeight{ (std::max)(height / 2, 1u) };
		const uint32_t tileCountX{ (halfWidth + kDepthOfFieldPassTileSize - 1) / kDepthOfFieldPassTileSize };
		const uint32_t tileCountY{ (halfHeight + kDepthOfFieldPassTileSize - 1) / kDepthOfFieldPassTileSize };
		constexpr rhi::TextureUsage kUavSrv{ rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource };
		constexpr rhi::TextureUsage kRtvSrv{ rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource };
		const bool scatterEnabled{ settings.scatterThreshold > 0.0f && !debugView };
		const bool temporalEnabled{ settings.temporalBlend > 0.0f && inputs.farHistory != nullptr
			&& inputs.nearHistory != nullptr && !debugView };

		const RGTextureHandle halfColor{ graph.CreateTexture(u8"DofHalfColor", MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16G16B16A16_Float, kUavSrv)) };
		const RGTextureHandle halfCoc{ graph.CreateTexture(u8"DofHalfCoc", MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16_Float, kUavSrv)) };
		const RGTextureHandle tile{ graph.CreateTexture(u8"DofTileMax", MakeTextureDesc(tileCountX, tileCountY, rhi::TextureFormat::R16G16_Float, kUavSrv)) };
		const RGTextureHandle tileDilated{ graph.CreateTexture(u8"DofTileDilated", MakeTextureDesc(tileCountX, tileCountY, rhi::TextureFormat::R16G16_Float, kUavSrv)) };
		const RGTextureHandle farLayer{ graph.CreateTexture(u8"DofFar", MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16G16B16A16_Float, kUavSrv)) };
		const RGTextureHandle nearLayer{ graph.CreateTexture(u8"DofNear", MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16G16B16A16_Float, kUavSrv)) };
		const RGTextureHandle output{ graph.CreateTexture(u8"SceneColorDof", MakeTextureDesc(width, height, rhi::TextureFormat::R16G16B16A16_Float, kUavSrv)) };
		RGTextureHandle scatterFar{};
		RGTextureHandle scatterNear{};
		RGBufferHandle spriteList{};
		RGBufferHandle spriteArgs{};
		if (scatterEnabled)
		{
			scatterFar = graph.CreateTexture(u8"DofScatterFar", MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16G16B16A16_Float, kRtvSrv));
			scatterNear = graph.CreateTexture(u8"DofScatterNear", MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16G16B16A16_Float, kRtvSrv));
			spriteList = graph.CreateBuffer(u8"DofSpriteList", MakeRawBufferDesc(static_cast<uint64_t>(kMaxSprites) * 32,
				rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource));
			spriteArgs = graph.CreateBuffer(u8"DofSpriteArgs", MakeRawBufferDesc(16,
				rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::Indirect));
		}

		// 共通定数(SRV/UAV index はパスごとに registry から詰める)。
		dofgen::gDofCB base{};
		base.width = width;
		base.height = height;
		base.halfWidth = halfWidth;
		base.halfHeight = halfHeight;
		base.tileCountX = tileCountX;
		base.tileCountY = tileCountY;
		base.cameraNear = view.GetNearPlane();
		base.focusDistance = (std::max)(settings.focusDistance, 0.01f);
		base.cocScale = ComputeCocScalePixels(settings, width) * (std::clamp)(settings.amount, 0.0f, 1.0f); // amount = CoC の倍率(0 = ボケなし)
		base.maxCocPixels = (std::max)(settings.maxCocPixels, 1.0f);
		base.debugView = debugView ? 1.0f : 0.0f;
		base.bladeCount = static_cast<float>(settings.bladeCount);
		base.bladeRotation = settings.bladeRotation;
		base.vignetteStrength = (std::clamp)(settings.vignetteStrength, 0.0f, 1.0f);
		base.scatterThreshold = scatterEnabled ? settings.scatterThreshold : 0.0f;
		base.maxSprites = kMaxSprites;
		base.temporalBlend = temporalEnabled ? (std::clamp)(settings.temporalBlend, 0.0f, 0.95f) : 0.0f;
		base.frameIndex = static_cast<uint32_t>(view.GetFrameIndex());
		base.historyValid = 0.0f;
		base.colorSrv = base.depthSrv = base.thinLayerSrv = base.halfColorUav = base.halfCocUav = kInvalidIndex;
		base.halfColorSrv = base.halfCocSrv = base.tileUav = base.tileSrv = base.tileDilatedUav = kInvalidIndex;
		base.farUav = base.nearUav = base.farSrv = base.nearSrv = base.outputUav = kInvalidIndex;
		base.spriteListUav = base.spriteArgsUav = base.spriteListSrv = base.velocitySrv = kInvalidIndex;
		base.historyFarSrv = base.historyNearSrv = base.temporalFarUav = base.temporalNearUav = kInvalidIndex;
		base.scatterFarSrv = base.scatterNearSrv = kInvalidIndex;

		struct PassData final
		{
			RGTextureSRV srv0{};
			RGTextureSRV srv1{};
			RGTextureSRV srv2{};
			RGTextureSRV srv3{};
			RGTextureSRV srv4{};
			RGTextureSRV srv5{};
			RGTextureSRV srv6{};
			RGTextureUAV uav0{};
			RGTextureUAV uav1{};
			RGBufferWriteAccess buf0{};
			RGBufferWriteAccess buf1{};
			RGBufferReadAccess bufRead0{};
			RGBufferReadAccess bufRead1{};
		};
		const bool hasThin{ inputs.thinLayer.IsValid() };

		// ---- 0. Scatter 引数の初期化 ----
		if (scatterEnabled)
		{
			(void)graph.AddComputePass<PassData>(u8"DofScatterClear",
				[&](ComputePassBuilder& builder, PassData& data)
				{
					data.buf0 = builder.Write(spriteArgs, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _scatterClearPipeline, base](
					const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
				{
					dofgen::gDofCB constants{ base };
					constants.spriteArgsUav = registry.GetUavIndex(data.buf0);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(1, 1, 1);
				});
		}

		// ---- 1. Setup ----
		(void)graph.AddComputePass<PassData>(u8"DofSetup",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(inputs.sceneColor));
				data.srv1 = builder.Read(graph.CreateSRV(inputs.sceneDepth));
				if (hasThin) { data.srv2 = builder.Read(graph.CreateSRV(inputs.thinLayer)); }
				data.uav0 = builder.Write(graph.CreateUAV(halfColor));
				data.uav1 = builder.Write(graph.CreateUAV(halfCoc));
				if (scatterEnabled)
				{
					data.buf0 = builder.Write(spriteList, rhi::PipelineAccess::UavCompute);
					data.buf1 = builder.ReadWrite(spriteArgs, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _setupPipeline, base, hasThin, scatterEnabled, halfWidth, halfHeight](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				dofgen::gDofCB constants{ base };
				constants.colorSrv = registry.GetSrvIndex(data.srv0);
				constants.depthSrv = registry.GetSrvIndex(data.srv1);
				constants.thinLayerSrv = hasThin ? registry.GetSrvIndex(data.srv2) : kInvalidIndex;
				constants.halfColorUav = registry.GetUavIndex(data.uav0);
				constants.halfCocUav = registry.GetUavIndex(data.uav1);
				if (scatterEnabled)
				{
					constants.spriteListUav = registry.GetUavIndex(data.buf0);
					constants.spriteArgsUav = registry.GetUavIndex(data.buf1);
				}
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((halfWidth + 7) / 8, (halfHeight + 7) / 8, 1);
			});

		// ---- 2. TileMax(group = tile)----
		(void)graph.AddComputePass<PassData>(u8"DofTileMax",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(halfCoc));
				data.uav0 = builder.Write(graph.CreateUAV(tile));
			},
			[device = &_device, pipeline = _tileMaxPipeline, base, tileCountX, tileCountY](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				dofgen::gDofCB constants{ base };
				constants.halfCocSrv = registry.GetSrvIndex(data.srv0);
				constants.tileUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(tileCountX, tileCountY, 1);
			});

		// ---- 3. Dilate ----
		(void)graph.AddComputePass<PassData>(u8"DofTileDilate",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(tile));
				data.uav0 = builder.Write(graph.CreateUAV(tileDilated));
			},
			[device = &_device, pipeline = _tileDilatePipeline, base, tileCountX, tileCountY](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				dofgen::gDofCB constants{ base };
				constants.tileSrv = registry.GetSrvIndex(data.srv0);
				constants.tileDilatedUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((tileCountX + 7) / 8, (tileCountY + 7) / 8, 1);
			});

		// ---- 4. Gather ----
		(void)graph.AddComputePass<PassData>(u8"DofGather",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(halfColor));
				data.srv1 = builder.Read(graph.CreateSRV(halfCoc));
				data.srv2 = builder.Read(graph.CreateSRV(tileDilated));
				data.uav0 = builder.Write(graph.CreateUAV(farLayer));
				data.uav1 = builder.Write(graph.CreateUAV(nearLayer));
			},
			[device = &_device, pipeline = _gatherPipeline, base, halfWidth, halfHeight](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				dofgen::gDofCB constants{ base };
				constants.halfColorSrv = registry.GetSrvIndex(data.srv0);
				constants.halfCocSrv = registry.GetSrvIndex(data.srv1);
				constants.tileSrv = registry.GetSrvIndex(data.srv2);
				constants.farUav = registry.GetUavIndex(data.uav0);
				constants.nearUav = registry.GetUavIndex(data.uav1);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((halfWidth + 7) / 8, (halfHeight + 7) / 8, 1);
			});

		// ---- 5. 輝点 scatter(間接 draw。far/near の 2 枚を Clear → 加算)----
		if (scatterEnabled)
		{
			struct ScatterData final
			{
				RGBufferReadAccess sprites{};
				RGBufferReadAccess args{};
				RGTextureHandle farTarget{};
				RGTextureHandle nearTarget{};
			};
			(void)graph.AddRasterPass<ScatterData>(u8"DofScatter",
				[&](RasterPassBuilder& builder, ScatterData& data)
				{
					data.sprites = builder.Read(spriteList, rhi::PipelineAccess::SrvNonPixel);
					data.args = builder.Read(spriteArgs, rhi::PipelineAccess::IndirectArgs);
					data.farTarget = builder.UseColorTarget(graph.CreateRTV(scatterFar), rhi::RenderTargetAction::Clear_Store);
					data.nearTarget = builder.UseColorTarget(graph.CreateRTV(scatterNear), rhi::RenderTargetAction::Clear_Store);
				},
				[device = &_device, pipeline = _scatterPipeline, base](
					const RenderGraphRegistry& registry, const ScatterData& data, rhi::CommandContext& ctx)
				{
					dofgen::gDofCB constants{ base };
					constants.spriteListSrv = registry.GetSrvIndex(data.sprites);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DrawIndirect(registry.GetBuffer(data.args), 0, 1);
				});
		}

		// ---- 6. テンポラル蓄積(far/near 層。履歴 cur を以降の消費先にする)----
		RGTextureHandle farFinal{ farLayer };
		RGTextureHandle nearFinal{ nearLayer };
		if (temporalEnabled)
		{
			const rhi::TextureDesc historyDesc{ MakeTextureDesc(halfWidth, halfHeight, rhi::TextureFormat::R16G16B16A16_Float, kUavSrv) };
			const HistoryTextureHandles farHistory{ inputs.farHistory->Import(graph, historyDesc, view.GetHistoryKey()) };
			const HistoryTextureHandles nearHistory{ inputs.nearHistory->Import(graph, historyDesc, view.GetHistoryKey()) };
			const bool valid{ farHistory.valid && nearHistory.valid };
			const bool hasVelocity{ inputs.velocity.IsValid() };
			(void)graph.AddComputePass<PassData>(u8"DofTemporal",
				[&](ComputePassBuilder& builder, PassData& data)
				{
					data.srv0 = builder.Read(graph.CreateSRV(farLayer));
					data.srv1 = builder.Read(graph.CreateSRV(nearLayer));
					data.srv2 = builder.Read(graph.CreateSRV(inputs.sceneDepth));
					if (hasVelocity) { data.srv3 = builder.Read(graph.CreateSRV(inputs.velocity)); }
					if (valid)
					{
						data.srv4 = builder.Read(graph.CreateSRV(farHistory.prev));
						data.srv5 = builder.Read(graph.CreateSRV(nearHistory.prev));
					}
					data.uav0 = builder.Write(graph.CreateUAV(farHistory.cur));
					data.uav1 = builder.Write(graph.CreateUAV(nearHistory.cur));
				},
				[device = &_device, pipeline = _temporalPipeline, base, valid, hasVelocity,
					viewConstantsVa = view.GetViewConstants(), halfWidth, halfHeight](
					const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
				{
					dofgen::gDofCB constants{ base };
					constants.farSrv = registry.GetSrvIndex(data.srv0);
					constants.nearSrv = registry.GetSrvIndex(data.srv1);
					constants.depthSrv = registry.GetSrvIndex(data.srv2);
					constants.velocitySrv = hasVelocity ? registry.GetSrvIndex(data.srv3) : kInvalidIndex;
					constants.historyValid = valid ? 1.0f : 0.0f;
					if (valid)
					{
						constants.historyFarSrv = registry.GetSrvIndex(data.srv4);
						constants.historyNearSrv = registry.GetSrvIndex(data.srv5);
					}
					constants.temporalFarUav = registry.GetUavIndex(data.uav0);
					constants.temporalNearUav = registry.GetUavIndex(data.uav1);
					ctx.SetPipeline(pipeline);
					SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstantsVa); // b1: カメラ再投影
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((halfWidth + 7) / 8, (halfHeight + 7) / 8, 1);
				});
			farFinal = farHistory.cur;
			nearFinal = nearHistory.cur;
		}

		// ---- 7. Composite ----
		(void)graph.AddComputePass<PassData>(u8"DofComposite",
			[&](ComputePassBuilder& builder, PassData& data)
			{
				data.srv0 = builder.Read(graph.CreateSRV(inputs.sceneColor));
				data.srv1 = builder.Read(graph.CreateSRV(inputs.sceneDepth));
				data.srv2 = builder.Read(graph.CreateSRV(farFinal));
				data.srv3 = builder.Read(graph.CreateSRV(nearFinal));
				if (hasThin) { data.srv4 = builder.Read(graph.CreateSRV(inputs.thinLayer)); }
				if (scatterEnabled)
				{
					data.srv5 = builder.Read(graph.CreateSRV(scatterFar));
					data.srv6 = builder.Read(graph.CreateSRV(scatterNear));
				}
				data.uav0 = builder.Write(graph.CreateUAV(output));
			},
			[device = &_device, pipeline = _compositePipeline, base, hasThin, scatterEnabled, width, height](
				const RenderGraphRegistry& registry, const PassData& data, rhi::CommandContext& ctx)
			{
				dofgen::gDofCB constants{ base };
				constants.colorSrv = registry.GetSrvIndex(data.srv0);
				constants.depthSrv = registry.GetSrvIndex(data.srv1);
				constants.farSrv = registry.GetSrvIndex(data.srv2);
				constants.nearSrv = registry.GetSrvIndex(data.srv3);
				constants.thinLayerSrv = hasThin ? registry.GetSrvIndex(data.srv4) : kInvalidIndex;
				if (scatterEnabled)
				{
					constants.scatterFarSrv = registry.GetSrvIndex(data.srv5);
					constants.scatterNearSrv = registry.GetSrvIndex(data.srv6);
				}
				constants.outputUav = registry.GetUavIndex(data.uav0);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return output;
	}
}
