#include "SpdPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <cstdint>

// ZenShaderCompiler 生成のパス定数ミラー(全エントリで共有。レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/Core/SpdDownsample.CsSpdDownsampleAvg.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		// SPD が 1 パスで生成できる最大レベル数(mipUavIndices は 12 スロット)。
		constexpr uint16_t kSpdMaxLevels{ 12 };
		// アトミックカウンタの固定スロット数(= 対応スライス上限)。クリアはこの全域を対象にする。
		constexpr uint32_t kSpdAtomicSlots{ 64 };
		// mip6 受け渡しスクラッチの 1 スライスあたり要素数(最大 64x64 texel × RGBA)。
		constexpr uint32_t kSpdScratchPerSlice{ 64u * 64u * 4u };
	}

	SpdPass::SpdPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("ZnShaders.Core.SpdDownsample", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = makePipeline("CsSpdClearAtomic", u8"SpdClearAtomicPipeline");
		_pipelines[static_cast<uint8_t>(SpdReduction::Average)] = makePipeline("CsSpdDownsampleAvg", u8"SpdDownsampleAvgPipeline");
		_pipelines[static_cast<uint8_t>(SpdReduction::Min)] = makePipeline("CsSpdDownsampleMin", u8"SpdDownsampleMinPipeline");
		_pipelines[static_cast<uint8_t>(SpdReduction::Max)] = makePipeline("CsSpdDownsampleMax", u8"SpdDownsampleMaxPipeline");

		// ワークグループ間カウンタ(固定 64 スロット)。SPD が使用後 0 へ戻すので初回のみクリアすればよい。
		rhi::BufferDesc atomicDesc{};
		atomicDesc.sizeInBytes = kSpdAtomicSlots * sizeof(uint32_t);
		atomicDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		atomicDesc.memory = rhi::MemoryAccess::GpuOnly;
		atomicDesc.debugName = u8"SpdAtomicCounter";
		_atomic = device.CreateBuffer(atomicDesc);

		// mip6 受け渡しスクラッチ(1 スライス分。クリア不要)。
		rhi::BufferDesc scratchDesc{};
		scratchDesc.sizeInBytes = kSpdScratchPerSlice * sizeof(uint32_t);
		scratchDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		scratchDesc.memory = rhi::MemoryAccess::GpuOnly;
		scratchDesc.debugName = u8"SpdScratch";
		_scratch = device.CreateBuffer(scratchDesc);
	}

	SpdPass::~SpdPass()
	{
		if (_scratch.IsValid()) { _device.DestroyBuffer(_scratch); }
		if (_atomic.IsValid()) { _device.DestroyBuffer(_atomic); }
	}

	void SpdPass::AddPass(RenderGraph& graph, RGTextureSRV source, uint32_t sourceWidth, uint32_t sourceHeight,
		uint32_t outputWidth, uint32_t outputHeight,
		RGTextureHandle chain, uint16_t baseOutputMip, uint16_t numLevels, SpdReduction reduction)
	{
		ZEN_EXPECTS(numLevels >= 1 && numLevels <= kSpdMaxLevels);
		ZEN_EXPECTS(outputWidth >= 1 && outputHeight >= 1);
		// 初段の 2x2 写像が列/行を取りこぼさない条件(縮小率 2 以下)。
		ZEN_EXPECTS(sourceWidth <= outputWidth * 2 && sourceHeight <= outputHeight * 2);

		// タイルは出力レベル 0 を基準に敷く(1 タイル = 出力 32x32)。ソースが出力の 2 倍未満でも
		// 出力の全テクセルが書かれる(はみ出したソース読みは端クランプ)。
		const uint32_t xTiles{ (outputWidth + 31u) / 32u };
		const uint32_t yTiles{ (outputHeight + 31u) / 32u };
		const uint32_t numWorkGroups{ xTiles * yTiles };

		const RGBufferHandle atomic{ graph.ImportBuffer(u8"SpdAtomicCounter", _atomic,
			_device.GetBufferDesc(_atomic), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
		const RGBufferHandle scratch{ graph.ImportBuffer(u8"SpdScratch", _scratch,
			_device.GetBufferDesc(_scratch), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };

		// アトミックの初回ゼロ初期化(バッファ生成直後の未定義値を消す。以降は SPD が自己維持する)。
		if (!_atomicCleared)
		{
			_atomicCleared = true;
			struct ClearPassData
			{
				RGBufferWriteAccess atomic{};
			};
			(void)graph.AddComputePass<ClearPassData>(
				u8"SpdClearAtomic",
				[&](ComputePassBuilder& builder, ClearPassData& passData)
				{
					passData.atomic = builder.Write(atomic, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _clearPipeline](
					const RenderGraphRegistry& registry, const ClearPassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gSpdConstantsCB constants{};
					constants.atomicIndex = registry.GetUavIndex(passData.atomic);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(1, 1, 1); // 64 スレッドで 64 スロット全クリア
				});
		}

		struct SpdPassData
		{
			RGTextureSRV source{};
			RGTextureUAV mips[kSpdMaxLevels]{};
			RGBufferWriteAccess atomic{};
			RGBufferWriteAccess scratch{};
		};
		(void)graph.AddComputePass<SpdPassData>(
			u8"SpdDownsample",
			[&](ComputePassBuilder& builder, SpdPassData& passData)
			{
				passData.source = builder.Read(source);
				for (uint16_t k{ 0 }; k < numLevels; ++k)
				{
					// 出力レベル k は chain の mip (baseOutputMip + k)。SPD は RWTexture2DArray で書くので
					// 次元を Texture2DArray に上書きする(非配列テクスチャでも ArraySize=1 の配列ビュー)。
					passData.mips[k] = builder.Write(graph.CreateUAV(chain,
						RGTextureSubresourceRange::Mip(static_cast<uint16_t>(baseOutputMip + k)),
						rhi::TextureViewDimension::Texture2DArray));
				}
				passData.atomic = builder.ReadWrite(atomic, rhi::PipelineAccess::UavCompute);
				passData.scratch = builder.ReadWrite(scratch, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _pipelines[static_cast<uint8_t>(reduction)], numLevels, numWorkGroups,
				xTiles, yTiles, sourceWidth, sourceHeight, outputWidth, outputHeight](
				const RenderGraphRegistry& registry, const SpdPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gSpdConstantsCB constants{};
				constants.mips = numLevels;
				constants.numWorkGroups = numWorkGroups;
				constants.workGroupOffset[0] = 0;
				constants.workGroupOffset[1] = 0;
				// 出力グリッド → ソースの写像スケール(source = output * 2 なら 1 = 従来と同一の 2x2 読み)。
				constants.sourceScale = Vector2f{
					static_cast<float>(sourceWidth) / static_cast<float>(outputWidth * 2),
					static_cast<float>(sourceHeight) / static_cast<float>(outputHeight * 2) };
				constants.sourceMax[0] = sourceWidth - 1;
				constants.sourceMax[1] = sourceHeight - 1;
				constants.sourceIndex = registry.GetSrvIndex(passData.source);
				constants.atomicIndex = registry.GetUavIndex(passData.atomic);
				constants.scratchIndex = registry.GetUavIndex(passData.scratch);
				for (uint16_t k{ 0 }; k < numLevels; ++k)
				{
					constants.mipUavIndices[k >> 2][k & 3] = registry.GetUavIndex(passData.mips[k]);
				}
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(xTiles, yTiles, 1); // スライス数 1
			});
	}
}
