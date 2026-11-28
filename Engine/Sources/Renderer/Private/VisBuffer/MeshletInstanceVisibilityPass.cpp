#include "MeshletInstanceVisibilityPass.h"
#include "MeshletCullPass.h"
#include "MeshletScene.h"
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <Passes/MeshletInstanceVisibility.CsMeshletInstanceVisibilityMark.g.h>

namespace zen
{
	namespace
	{
		CVarBool GCVarStreamingOcclusionHidden(u8"r.Streaming.OcclusionHidden", true,
			u8"テクスチャストリーミングの見積もりで、視錐台の内側でも GPU のカリングで 1 クラスタも描かれなかったインスタンス(他の物に隠れている)を"
			u8"視錐台の外と同じ扱いにする(r.Streaming.HiddenScale 倍 = 既定 1 段粗く要求)。判定は数フレーム遅れ。0 = 視錐台だけを見る。"
			u8"要 r.VisBuffer 1(無ければ全部見えている扱い)");

		using VisibilityConstants = generated::targets::windows_dx12::gMeshletInstanceVisibilityCB;

		// 結果が来ないフレームがこれだけ続いたら、展開済みのビットを捨てる(古い判定を使い続けない)。
		constexpr uint64_t kStaleFrames{ 8 };
	}

	MeshletInstanceVisibilityPass::MeshletInstanceVisibilityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc clear{};
		clear.computeShader = shaders.GetBytecode("Passes.MeshletInstanceVisibility", "CsMeshletInstanceVisibilityClear");
		clear.debugName = u8"MeshletInstanceVisibilityClear";
		_clearPipeline = psoCache.GetOrCreate(clear);
		rhi::ComputePipelineDesc mark{};
		mark.computeShader = shaders.GetBytecode("Passes.MeshletInstanceVisibility", "CsMeshletInstanceVisibilityMark");
		mark.debugName = u8"MeshletInstanceVisibilityMark";
		_markPipeline = psoCache.GetOrCreate(mark);
	}

	void MeshletInstanceVisibilityPass::Resolve(const MeshletScene& scene, ViewState& state, const uint64_t frameIndex) const
	{
		ViewState::InstanceVisibilityState& visibility{ state.instanceVisibility };
		const uint32_t ring{ static_cast<uint32_t>(frameIndex % rhi::MaxFramesInFlight) };
		ViewState::InstanceVisibilityState::InFlightSlot& slot{ visibility.inFlight[ring] };
		// このリングの位置を写したのがちょうど MaxFramesInFlight 前のフレームなら、GPU は写し終えている(Device::BeginFrame が待っている)。
		const bool ready{ slot.armed && visibility.readback.IsValid() && frameIndex >= rhi::MaxFramesInFlight
			&& slot.frameIndex == frameIndex - rhi::MaxFramesInFlight };
		if (ready)
		{
			const uint32_t* const words{ static_cast<const uint32_t*>(_device.GetMappedAddress(visibility.readback))
				+ static_cast<size_t>(ring) * visibility.capacityWords };
			const uint32_t wordCount{ slot.wordCount };
			std::vector<uint64_t>& occluded{ visibility.occludedByInstanceIndex };
			std::fill(occluded.begin(), occluded.end(), 0ull);
			scene.ForEachHandleSlot([&occluded, words, wordCount](const uint32_t gpuSlot, const uint64_t handleRaw)
				{
					const uint32_t word{ gpuSlot >> 5 };
					if (word >= wordCount)
					{
						return; // 写した後に増えたスロット = まだ分からない(見えている扱い)
					}
					if ((words[word] & (1u << (gpuSlot & 31u))) != 0)
					{
						return; // 1 クラスタ以上描かれた
					}
					const uint32_t index{ static_cast<uint32_t>(handleRaw & MeshHandle::kIndexMask) };
					const size_t bitWord{ index >> 6 };
					if (bitWord >= occluded.size())
					{
						occluded.resize(bitWord + 1, 0ull);
					}
					occluded[bitWord] |= 1ull << (index & 63u);
				});
			visibility.resolvedFrame = frameIndex;
		}
		else if (frameIndex > visibility.resolvedFrame + kStaleFrames)
		{
			visibility.occludedByInstanceIndex.clear();
		}
		slot.armed = false;
	}

	void MeshletInstanceVisibilityPass::AddPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
		ViewState& state, const uint64_t frameIndex)
	{
		if (!GCVarStreamingOcclusionHidden.Get() || !cull.visibleList.IsValid() || !cull.counters.IsValid() || cull.capacity == 0)
		{
			return;
		}
		const uint32_t wordCount{ (scene.InstanceCount() + 31u) / 32u };
		if (wordCount == 0)
		{
			return;
		}
		ViewState::InstanceVisibilityState& visibility{ state.instanceVisibility };
		if (wordCount > visibility.capacityWords)
		{
			// 作り直す(余裕を持って 2 倍)。古いバッファへ写している途中のフレームは捨てる(次に読めるのは MaxFramesInFlight 後)。
			if (visibility.readback.IsValid())
			{
				_device.DestroyBuffer(visibility.readback);
			}
			visibility.capacityWords = (std::max)(std::bit_ceil(wordCount) * 2u, 256u);
			const uint64_t bytes{ static_cast<uint64_t>(rhi::MaxFramesInFlight) * visibility.capacityWords * sizeof(uint32_t) };
			visibility.readback = _device.CreateBuffer({ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"MeshletInstanceVisibilityReadback" });
			std::memset(_device.GetMappedAddress(visibility.readback), 0, static_cast<size_t>(bytes));
			for (ViewState::InstanceVisibilityState::InFlightSlot& slot : visibility.inFlight)
			{
				slot.armed = false;
			}
		}
		const uint32_t ring{ static_cast<uint32_t>(frameIndex % rhi::MaxFramesInFlight) };
		visibility.inFlight[ring] = ViewState::InstanceVisibilityState::InFlightSlot{ .frameIndex = frameIndex, .wordCount = wordCount, .armed = true };

		const uint64_t bitsBytes{ static_cast<uint64_t>(wordCount) * sizeof(uint32_t) };
		const RGBufferHandle bits{ graph.CreateBuffer(u8"MeshletInstanceVisibility", rhi::BufferDesc{ .sizeInBytes = bitsBytes,
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::GpuOnly }) };

		VisibilityConstants base{};
		base.visibleListSrv = 0xFFFFFFFFu;
		base.countersSrv = 0xFFFFFFFFu;
		base.bitsUav = 0xFFFFFFFFu;
		base.wordCount = wordCount;
		base.visibleMeshletCapacity = cull.capacity;

		struct ClearData final
		{
			RGBufferWriteAccess bits{};
		};
		graph.AddComputePass<ClearData>(u8"MeshletInstanceVisibilityClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.bits = builder.Write(bits, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _clearPipeline, base](const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				VisibilityConstants constants{ base };
				constants.bitsUav = registry.GetUavIndex(data.bits);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((constants.wordCount + 63u) / 64u, 1, 1);
			});

		struct MarkData final
		{
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess counters{};
			RGBufferWriteAccess bits{};
		};
		graph.AddComputePass<MarkData>(u8"MeshletInstanceVisibilityMark",
			[&](ComputePassBuilder& builder, MarkData& data)
			{
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute);
				data.bits = builder.ReadWrite(bits, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _markPipeline, base](const RenderGraphRegistry& registry, const MarkData& data, rhi::CommandContext& ctx)
			{
				VisibilityConstants constants{ base };
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.bitsUav = registry.GetUavIndex(data.bits);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// 件数は GPU にしか無い(counters)。容量ぶん起動して、シェーダが件数で打ち切る。
				DispatchTiled2D(ctx, (constants.visibleMeshletCapacity + 63u) / 64u);
			});

		struct CopyData final
		{
			RGBufferReadAccess bits{};
		};
		graph.AddComputePass<CopyData>(u8"MeshletInstanceVisibilityReadback",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.bits = builder.Read(bits, rhi::PipelineAccess::CopySrc);
				builder.SideEffect(); // 出力はグラフの外の読み戻しバッファ
			},
			[readback = visibility.readback, offset = static_cast<uint64_t>(ring) * visibility.capacityWords * sizeof(uint32_t), bitsBytes](
				const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, offset, registry.GetBuffer(data.bits), 0, bitsBytes);
			});
	}
}
