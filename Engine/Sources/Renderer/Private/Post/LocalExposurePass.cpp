#include "LocalExposurePass.h"
#include <ZnRenderer/PostProcess/LocalExposureMath.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// パス定数(b2)の生成ミラー(全エントリ共有)。
#include <Passes/LocalExposure.CsLocalExposureSplat.g.h>

namespace zen
{
	namespace localexposuregen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kLocalExposureInvalidIndex{ 0xFFFFFFFFu };

		[[nodiscard]] rhi::BufferDesc GridBufferDesc(const uint32_t gridWidth, const uint32_t gridHeight)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = localexposure::GridBufferBytes(gridWidth, gridHeight);
			desc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopySrc;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
	}

	LocalExposurePass::LocalExposurePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.LocalExposure", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = makeComputePipeline("CsLocalExposureClear", u8"LocalExposureClearPipeline");
		_splatPipeline = makeComputePipeline("CsLocalExposureSplat", u8"LocalExposureSplatPipeline");
		_filterPipeline = makeComputePipeline("CsLocalExposureFilter", u8"LocalExposureFilterPipeline");
	}

	LocalExposureGrid LocalExposurePass::AddPasses(RenderGraph& graph, const LocalExposureGridInputs& inputs)
	{
		// 寸法は入力テクスチャそのものから取る(呼び手の持つ寸法は使わない = AutoExposurePass と同じ理由)。
		const rhi::TextureDesc& sceneColorDesc{ graph.GetTextureDesc(inputs.sceneColor) };
		const uint32_t width{ sceneColorDesc.width };
		const uint32_t height{ sceneColorDesc.height };

		LocalExposureGrid result{};
		result.gridWidth = localexposure::GridDimension(width);
		result.gridHeight = localexposure::GridDimension(height);
		const uint32_t gridWidth{ result.gridWidth };
		const uint32_t gridHeight{ result.gridHeight };
		const rhi::BufferDesc bufferDesc{ GridBufferDesc(gridWidth, gridHeight) };

		localexposuregen::gLocalExposureCB base{};
		base.sceneColorIndex = kLocalExposureInvalidIndex;
		base.exposureBufferIndex = kLocalExposureInvalidIndex;
		base.manualExposure = inputs.manualExposure;
		base.middleGray = inputs.middleGray;
		base.compensationEV = inputs.compensationEV;
		base.width = width;
		base.height = height;
		base.gridWidth = gridWidth;
		base.gridHeight = gridHeight;
		base.accumUavIndex = kLocalExposureInvalidIndex;
		base.sourceSrvIndex = kLocalExposureInvalidIndex;
		base.destUavIndex = kLocalExposureInvalidIndex;

		// ---- 0. クリア: グラフの一時バッファは初期値が保証されない(プールの再利用・ゼロ埋めなしの確保)。集計の前に必ず 0 にする。 ----
		const RGBufferHandle accum{ graph.CreateBuffer(u8"LocalExposureAccum", bufferDesc) };
		struct ClearPassData
		{
			RGBufferWriteAccess accum{};
		};
		(void)graph.AddComputePass<ClearPassData>(u8"LocalExposureClear",
			[&](ComputePassBuilder& builder, ClearPassData& data)
			{
				data.accum = builder.Write(accum, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _clearPipeline, base, gridWidth, gridHeight](
				const RenderGraphRegistry& registry, const ClearPassData& data, rhi::CommandContext& ctx)
			{
				localexposuregen::gLocalExposureCB constants{ base };
				constants.accumUavIndex = registry.GetUavIndex(data.accum);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((gridWidth + 7) / 8, (gridHeight + 7) / 8, 1); // 1 スレッド = 1 タイル
			});

		// ---- 1. 集計(16×16 のグループ = タイルの 1/4)。 ----
		struct SplatPassData
		{
			RGTextureSRV sceneColor{};
			RGBufferReadAccess exposureState{};
			bool hasExposureState{ false };
			RGBufferWriteAccess accum{};
		};
		(void)graph.AddComputePass<SplatPassData>(u8"LocalExposureSplat",
			[&](ComputePassBuilder& builder, SplatPassData& data)
			{
				data.sceneColor = builder.Read(graph.CreateSRV(inputs.sceneColor), rhi::PipelineAccess::SrvCompute);
				if (inputs.exposureState.IsValid())
				{
					data.exposureState = builder.Read(inputs.exposureState, rhi::PipelineAccess::SrvCompute);
					data.hasExposureState = true;
				}
				data.accum = builder.ReadWrite(accum, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _splatPipeline, base, width, height](
				const RenderGraphRegistry& registry, const SplatPassData& data, rhi::CommandContext& ctx)
			{
				localexposuregen::gLocalExposureCB constants{ base };
				constants.sceneColorIndex = registry.GetSrvIndex(data.sceneColor);
				constants.exposureBufferIndex = data.hasExposureState ? registry.GetSrvIndex(data.exposureState) : kLocalExposureInvalidIndex;
				constants.accumUavIndex = registry.GetUavIndex(data.accum);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			});

		// ---- 2. 平滑化: X(集計 → A)→ Y(A → B)→ 輝度(B → A)。和と重みを別々に平滑化する。 ----
		const RGBufferHandle bufferA{ graph.CreateBuffer(u8"LocalExposureGrid", bufferDesc) };
		const RGBufferHandle bufferB{ graph.CreateBuffer(u8"LocalExposureGridScratch", bufferDesc) };
		struct FilterPassData
		{
			RGBufferReadAccess source{};
			RGBufferWriteAccess dest{};
		};
		const auto addFilter = [&](const char8_t* name, const RGBufferHandle source, const RGBufferHandle dest, const uint32_t axis,
			const bool sourceIsInteger)
		{
			(void)graph.AddComputePass<FilterPassData>(name,
				[&](ComputePassBuilder& builder, FilterPassData& data)
				{
					data.source = builder.Read(source, rhi::PipelineAccess::SrvCompute);
					data.dest = builder.Write(dest, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _filterPipeline, base, axis, sourceIsInteger, gridWidth, gridHeight](
					const RenderGraphRegistry& registry, const FilterPassData& data, rhi::CommandContext& ctx)
				{
					localexposuregen::gLocalExposureCB constants{ base };
					constants.sourceSrvIndex = registry.GetSrvIndex(data.source);
					constants.destUavIndex = registry.GetUavIndex(data.dest);
					constants.axis = axis;
					constants.sourceIsInteger = sourceIsInteger ? 1u : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((gridWidth + 7) / 8, (gridHeight + 7) / 8, 1);
				});
		};
		addFilter(u8"LocalExposureFilterX", accum, bufferA, 0, true);
		addFilter(u8"LocalExposureFilterY", bufferA, bufferB, 1, false);
		addFilter(u8"LocalExposureFilterLuminance", bufferB, bufferA, 2, false);

		result.grid = bufferA;
		result.accum = accum;
		return result;
	}
}
