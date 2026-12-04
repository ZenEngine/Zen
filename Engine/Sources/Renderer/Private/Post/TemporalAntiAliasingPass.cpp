#include "TemporalAntiAliasingPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>

// ZenShaderCompiler 生成のパス定数ミラー(4 エントリは同じ gTaa を共有する)。
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <Passes/TemporalAntiAliasing.CsTaaResolve.g.h>

namespace zen
{
	namespace temporalaagen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kTemporalAntiAliasingPassInvalidIndex{ 0xFFFFFFFFu };
		constexpr uint32_t kTemporalAntiAliasingPassGroupSize{ 8 };

		[[nodiscard]] rhi::TextureDesc TemporalAntiAliasingPassMakeTextureDesc(const uint32_t width, const uint32_t height, const rhi::TextureFormat format)
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return desc;
		}

		[[nodiscard]] rhi::PipelineHandle MakePipeline(ShaderLibrary& shaders, PsoCache& psoCache, const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.TemporalAntiAliasing", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		}
	}

	TemporalAntiAliasingPass::TemporalAntiAliasingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		_clearPipeline = MakePipeline(shaders, psoCache, "CsTaaClear", u8"TaaClearPipeline");
		_preparePipeline = MakePipeline(shaders, psoCache, "CsTaaPrepare", u8"TaaPreparePipeline");
		_resolvePipeline = MakePipeline(shaders, psoCache, "CsTaaResolve", u8"TaaResolvePipeline");
		_sharpenPipeline = MakePipeline(shaders, psoCache, "CsTaaSharpen", u8"TaaSharpenPipeline");
	}

	TemporalAntiAliasingPass::~TemporalAntiAliasingPass()
	{
	}

	Vector4f TemporalAntiAliasingPass::DepthToLinearCoefficients(const Matrix44f& viewToClip) noexcept
	{
		float m[16];
		std::memcpy(m, &viewToClip, sizeof(m));
		// clip.z = A·z + B、clip.w = C·z + D(z = view 空間の z。列優先 m[col*4 + row])。
		return Vector4f{ m[10], m[14], m[11], m[15] };
	}

	float TemporalAntiAliasingPass::RcasSharpness(const float sharpness) noexcept
	{
		const float clamped{ std::clamp(sharpness, 0.0f, 1.0f) };
		return std::exp2(-(2.0f - 2.0f * clamped));
	}

	RGTextureHandle TemporalAntiAliasingPass::AddPasses(RenderGraph& graph, const TemporalAntiAliasingInputs& inputs, RenderView& view,
		HistoryTexture& colorHistory, HistoryTexture& accumulationHistory, const TemporalAntiAliasingSettings& settings)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		const uint32_t groupsX{ (width + kTemporalAntiAliasingPassGroupSize - 1) / kTemporalAntiAliasingPassGroupSize };
		const uint32_t groupsY{ (height + kTemporalAntiAliasingPassGroupSize - 1) / kTemporalAntiAliasingPassGroupSize };

		// 履歴 2 本は同じ key で import する。どちらかが無効(初回・リサイズ・epoch・フレーム飛び)なら両方とも読まない。
		const HistoryTextureHandles color{ colorHistory.Import(graph,
			TemporalAntiAliasingPassMakeTextureDesc(width, height, rhi::TextureFormat::R16G16B16A16_Float), view.GetHistoryKey()) };
		const HistoryTextureHandles accumulation{ accumulationHistory.Import(graph,
			TemporalAntiAliasingPassMakeTextureDesc(width, height, rhi::TextureFormat::R8_Unorm), view.GetHistoryKey()) };
		const bool historyValid{ color.valid && accumulation.valid };

		const RGTextureHandle dilatedMotion{ graph.CreateTexture(u8"TaaDilatedMotion",
			TemporalAntiAliasingPassMakeTextureDesc(width, height, rhi::TextureFormat::R16G16_Float)) };
		const RGTextureHandle dilatedDepth{ graph.CreateTexture(u8"TaaDilatedDepth",
			TemporalAntiAliasingPassMakeTextureDesc(width, height, rhi::TextureFormat::R32G32_Float)) };
		const RGTextureHandle reconstructedDepth{ graph.CreateTexture(u8"TaaReconstructedDepth",
			TemporalAntiAliasingPassMakeTextureDesc(width, height, rhi::TextureFormat::R32_Uint)) };

		temporalaagen::gTemporalAACB base{};
		base.colorIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.depthIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.velocityIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.reactiveIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.historyColorIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.historyAccumulationIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.dilatedMotionIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.dilatedMotionUav = kTemporalAntiAliasingPassInvalidIndex;
		base.dilatedDepthIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.dilatedDepthUav = kTemporalAntiAliasingPassInvalidIndex;
		base.reconstructedDepthIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.reconstructedDepthUav = kTemporalAntiAliasingPassInvalidIndex;
		base.outputColorUav = kTemporalAntiAliasingPassInvalidIndex;
		base.outputAccumulationUav = kTemporalAntiAliasingPassInvalidIndex;
		base.sharpenInputIndex = kTemporalAntiAliasingPassInvalidIndex;
		base.sharpenOutputUav = kTemporalAntiAliasingPassInvalidIndex;
		base.width = width;
		base.height = height;
		base.historyValid = historyValid ? 1u : 0u;
		base.depthToLinear = DepthToLinearCoefficients(view.GetViewToClip());
		base.sharpness = RcasSharpness(settings.sharpness);
		const rhi::GpuVirtualAddress viewConstants{ view.GetViewConstants() };

		// ---- 1. 再構成深度を 0(reverse-Z の最遠)で埋める。 ----
		struct ClearData final { RGTextureUAV reconstructed{}; };
		(void)graph.AddComputePass<ClearData>(u8"TaaClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.reconstructed = builder.Write(graph.CreateUAV(reconstructedDepth));
			},
			[device = &_device, pipeline = _clearPipeline, base, viewConstants, groupsX, groupsY](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				temporalaagen::gTemporalAACB constants{ base };
				constants.reconstructedDepthUav = registry.GetUavIndex(data.reconstructed);
				ctx.SetPipeline(pipeline);
				SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstants);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		// ---- 2. dilated MV・深度と、前フレームの位置への深度の散布。 ----
		struct PrepareData final
		{
			RGTextureSRV depth{};
			RGTextureSRV velocity{};
			RGTextureUAV dilatedMotion{};
			RGTextureUAV dilatedDepth{};
			RGTextureUAV reconstructed{};
		};
		(void)graph.AddComputePass<PrepareData>(u8"TaaPrepare",
			[&](ComputePassBuilder& builder, PrepareData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.sceneDepth));
				data.velocity = builder.Read(graph.CreateSRV(inputs.velocity));
				data.dilatedMotion = builder.Write(graph.CreateUAV(dilatedMotion));
				data.dilatedDepth = builder.Write(graph.CreateUAV(dilatedDepth));
				data.reconstructed = builder.ReadWrite(graph.CreateUAV(reconstructedDepth));
			},
			[device = &_device, pipeline = _preparePipeline, base, viewConstants, groupsX, groupsY](
				const RenderGraphRegistry& registry, const PrepareData& data, rhi::CommandContext& ctx)
			{
				temporalaagen::gTemporalAACB constants{ base };
				constants.depthIndex = registry.GetSrvIndex(data.depth);
				constants.velocityIndex = registry.GetSrvIndex(data.velocity);
				constants.dilatedMotionUav = registry.GetUavIndex(data.dilatedMotion);
				constants.dilatedDepthUav = registry.GetUavIndex(data.dilatedDepth);
				constants.reconstructedDepthUav = registry.GetUavIndex(data.reconstructed);
				ctx.SetPipeline(pipeline);
				SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstants);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		// ---- 3. resolve(履歴の色と蓄積の cur を全画素上書き)。 ----
		struct ResolveData final
		{
			RGTextureSRV color{};
			RGTextureSRV reactive{};
			RGTextureSRV historyColor{};
			RGTextureSRV historyAccumulation{};
			RGTextureSRV dilatedMotion{};
			RGTextureSRV dilatedDepth{};
			RGTextureSRV reconstructed{};
			RGTextureUAV outputColor{};
			RGTextureUAV outputAccumulation{};
		};
		const bool hasReactive{ inputs.reactiveMask.IsValid() };
		(void)graph.AddComputePass<ResolveData>(u8"TaaResolve",
			[&](ComputePassBuilder& builder, ResolveData& data)
			{
				data.color = builder.Read(graph.CreateSRV(inputs.sceneColor));
				if (hasReactive)
				{
					data.reactive = builder.Read(graph.CreateSRV(inputs.reactiveMask));
				}
				if (historyValid)
				{
					data.historyColor = builder.Read(graph.CreateSRV(color.prev));
					data.historyAccumulation = builder.Read(graph.CreateSRV(accumulation.prev));
				}
				data.dilatedMotion = builder.Read(graph.CreateSRV(dilatedMotion));
				data.dilatedDepth = builder.Read(graph.CreateSRV(dilatedDepth));
				data.reconstructed = builder.Read(graph.CreateSRV(reconstructedDepth));
				data.outputColor = builder.Write(graph.CreateUAV(color.cur));
				data.outputAccumulation = builder.Write(graph.CreateUAV(accumulation.cur));
			},
			[device = &_device, pipeline = _resolvePipeline, base, viewConstants, groupsX, groupsY, hasReactive, historyValid](
				const RenderGraphRegistry& registry, const ResolveData& data, rhi::CommandContext& ctx)
			{
				temporalaagen::gTemporalAACB constants{ base };
				constants.colorIndex = registry.GetSrvIndex(data.color);
				constants.reactiveIndex = hasReactive ? registry.GetSrvIndex(data.reactive) : kTemporalAntiAliasingPassInvalidIndex;
				if (historyValid)
				{
					constants.historyColorIndex = registry.GetSrvIndex(data.historyColor);
					constants.historyAccumulationIndex = registry.GetSrvIndex(data.historyAccumulation);
				}
				constants.dilatedMotionIndex = registry.GetSrvIndex(data.dilatedMotion);
				constants.dilatedDepthIndex = registry.GetSrvIndex(data.dilatedDepth);
				constants.reconstructedDepthIndex = registry.GetSrvIndex(data.reconstructed);
				constants.outputColorUav = registry.GetUavIndex(data.outputColor);
				constants.outputAccumulationUav = registry.GetUavIndex(data.outputAccumulation);
				ctx.SetPipeline(pipeline);
				SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstants);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		if (settings.sharpness <= 0.0f)
		{
			return color.cur;
		}

		// ---- 4. RCAS。履歴(色の cur)は汚さず、別のテクスチャを新しいシーンカラーにする。 ----
		const RGTextureHandle sharpened{ graph.CreateTexture(u8"SceneColorTaaSharpened",
			TemporalAntiAliasingPassMakeTextureDesc(width, height, rhi::TextureFormat::R16G16B16A16_Float)) };
		struct SharpenData final
		{
			RGTextureSRV input{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<SharpenData>(u8"TaaSharpen",
			[&](ComputePassBuilder& builder, SharpenData& data)
			{
				data.input = builder.Read(graph.CreateSRV(color.cur));
				data.output = builder.Write(graph.CreateUAV(sharpened));
			},
			[device = &_device, pipeline = _sharpenPipeline, base, viewConstants, groupsX, groupsY](
				const RenderGraphRegistry& registry, const SharpenData& data, rhi::CommandContext& ctx)
			{
				temporalaagen::gTemporalAACB constants{ base };
				constants.sharpenInputIndex = registry.GetSrvIndex(data.input);
				constants.sharpenOutputUav = registry.GetUavIndex(data.output);
				ctx.SetPipeline(pipeline);
				SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstants);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});
		return sharpened;
	}
}
