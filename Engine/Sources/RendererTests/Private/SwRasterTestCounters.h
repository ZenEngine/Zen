#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>

#include <array>
#include <cstdint>
#include <cstring>

namespace zen::test
{
	/**
	* SW ラスタの検証用カウンタ(VisBufferSwRasterPass::SetTestCountersForTests / MeshletShadowPass::SetSwTestCountersForTests)。
	* uint 2 個: [0] = スキャンライン版のループで描いた三角形、[1] = 矩形版のループで描いた三角形。
	* Begin でグラフに 0 で埋めたバッファを作り(Upload の 0 からコピー)、AddReadback で読み戻しを積み、グラフの実行後に Read で読む。
	*/
	class SwRasterTestCounters final
	{
	public:
		static constexpr uint64_t kBytes{ 16 };

		RGBufferHandle Begin(rhi::Device& device, RenderGraph& graph, const char8_t* name)
		{
			_device = &device;
			_zeros = device.CreateBuffer({ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
				.debugName = u8"SwRasterTestCountersZeros" });
			std::memset(device.GetMappedAddress(_zeros), 0, kBytes);
			_readback = device.CreateBuffer({ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"SwRasterTestCountersReadback" });
			const RGBufferHandle zeros{ graph.ImportBuffer(u8"SwRasterTestCountersZeros", _zeros,
				rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload },
				rhi::PipelineAccess::CopySrc, rhi::PipelineAccess::CopySrc) };
			rhi::BufferDesc desc{};
			desc.sizeInBytes = kBytes;
			desc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			_counters = graph.CreateBuffer(name, desc);
			struct ZeroData
			{
				RGBufferReadAccess zeros{};
				RGBufferWriteAccess counters{};
			};
			graph.AddComputePass<ZeroData>(u8"SwRasterTestCountersZero",
				[&](ComputePassBuilder& builder, ZeroData& data)
				{
					data.zeros = builder.Read(zeros, rhi::PipelineAccess::CopySrc);
					data.counters = builder.Write(_counters, rhi::PipelineAccess::CopyDst);
				},
				[](const RenderGraphRegistry& registry, const ZeroData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(registry.GetBuffer(data.counters), 0, registry.GetBuffer(data.zeros), 0, kBytes);
				});
			return _counters;
		}

		/** ラスタのパスを積んだ後に呼ぶ。 */
		void AddReadback(RenderGraph& graph)
		{
			const RGBufferHandle readback{ graph.ImportBuffer(u8"SwRasterTestCountersReadback", _readback,
				rhi::BufferDesc{ .sizeInBytes = kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData
			{
				RGBufferReadAccess counters{};
				RGBufferWriteAccess readback{};
			};
			graph.AddComputePass<CopyData>(u8"SwRasterTestCountersCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.counters = builder.Read(_counters, rhi::PipelineAccess::CopySrc);
					data.readback = builder.Write(readback, rhi::PipelineAccess::CopyDst);
				},
				[](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(registry.GetBuffer(data.readback), 0, registry.GetBuffer(data.counters), 0, kBytes);
				});
		}

		/** グラフの実行(WaitCpu)の後。{スキャンライン版, 矩形版}。バッファも片づける。 */
		std::array<uint32_t, 2> ReadAndDestroy()
		{
			std::array<uint32_t, 2> result{};
			std::memcpy(result.data(), _device->GetMappedAddress(_readback), sizeof(result));
			_device->DestroyBuffer(_readback);
			_device->DestroyBuffer(_zeros);
			return result;
		}

	private:
		rhi::Device* _device{ nullptr };
		rhi::BufferHandle _zeros{};
		rhi::BufferHandle _readback{};
		RGBufferHandle _counters{};
	};
}
