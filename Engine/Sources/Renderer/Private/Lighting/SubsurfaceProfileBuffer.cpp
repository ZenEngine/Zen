#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include "SubsurfaceKernel.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// 読み手: 遅延ライティング PS・SSS パス PS。
		constexpr rhi::PipelineAccess kProfileSteadyAccess{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
		constexpr size_t kTableBytes{ static_cast<size_t>(SubsurfaceProfileTable::kCapacity) * sizeof(SubsurfaceProfileGpu) };
		constexpr size_t kKernelCount{ static_cast<size_t>(SubsurfaceProfileTable::kCapacity) * kSubsurfaceKernelStride };
		constexpr size_t kKernelBytes{ kKernelCount * sizeof(SubsurfaceKernelTapGpu) };

		void WriteKernel(SubsurfaceKernelTapGpu* out, const SubsurfaceRgb& d, const uint32_t tapsPerSide, const float maxRadiusU)
		{
			const std::vector<SubsurfaceSeparableTap> taps{ BuildSubsurfaceSeparableKernel(d, tapsPerSide, maxRadiusU) };
			for (uint32_t i{ 0 }; i <= tapsPerSide; ++i)
			{
				out[i].offsetWs = taps[i].offsetWs;
				out[i].weight[0] = taps[i].weight[0];
				out[i].weight[1] = taps[i].weight[1];
				out[i].weight[2] = taps[i].weight[2];
			}
		}
	}

	void BuildSubsurfaceKernels(const Span<const SubsurfaceProfileGpu> entries, const float maxRadiusU,
		std::vector<SubsurfaceKernelTapGpu>& outKernels)
	{
		outKernels.assign(entries.size() * kSubsurfaceKernelStride, SubsurfaceKernelTapGpu{});
		for (size_t slot{ 0 }; slot < entries.size(); ++slot)
		{
			SubsurfaceKernelTapGpu* const out{ outKernels.data() + slot * kSubsurfaceKernelStride };
			// 同じ拡散距離の枠は積分し直さない(未使用の枠は全部既定値なので、実際に積分するのは使っている枠の数だけ)。
			bool copied{ false };
			for (size_t previous{ slot }; previous-- > 0;)
			{
				if (std::memcmp(entries[previous].diffusionDistance, entries[slot].diffusionDistance, sizeof(float) * 3) == 0)
				{
					std::memcpy(out, outKernels.data() + previous * kSubsurfaceKernelStride,
						sizeof(SubsurfaceKernelTapGpu) * kSubsurfaceKernelStride);
					copied = true;
					break;
				}
			}
			if (copied)
			{
				continue;
			}
			const SubsurfaceRgb d{ entries[slot].diffusionDistance[0], entries[slot].diffusionDistance[1], entries[slot].diffusionDistance[2] };
			WriteKernel(out + kSubsurfaceKernelBaseLow, d, kSubsurfaceKernelTapsLow, maxRadiusU);
			WriteKernel(out + kSubsurfaceKernelBaseHigh, d, kSubsurfaceKernelTapsHigh, maxRadiusU);
		}
	}

	SubsurfaceProfileBuffer::SubsurfaceProfileBuffer(rhi::Device& device)
		: _device{ device }
	{
		Create(_tableGpu, kTableBytes, u8"SubsurfaceProfileBuffer");
		Create(_kernelGpu, kKernelBytes, u8"SubsurfaceKernelBuffer");
	}

	SubsurfaceProfileBuffer::~SubsurfaceProfileBuffer()
	{
		Destroy(_tableGpu);
		Destroy(_kernelGpu);
	}

	void SubsurfaceProfileBuffer::Create(GpuTable& table, const size_t bytes, const char8_t* name)
	{
		rhi::BufferDesc desc{};
		desc.sizeInBytes = bytes;
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::GpuOnly;
		desc.debugName = name;
		table.buffer = _device.CreateBuffer(desc);
		table.bytes = bytes;
	}

	void SubsurfaceProfileBuffer::Destroy(GpuTable& table)
	{
		if (table.buffer.IsValid()) { _device.DestroyBuffer(table.buffer); }
		for (rhi::BufferHandle& staging : table.staging)
		{
			if (staging.IsValid()) { _device.DestroyBuffer(staging); }
		}
	}

	void SubsurfaceProfileBuffer::Flush(RenderGraph& graph, const float maxRadiusU)
	{
		const bool tableDirty{ _table.IsDirty() };
		if (_tableGpu.buffer.IsValid() && tableDirty)
		{
			_table.ClearDirty();
			Upload(graph, _tableGpu, _table.Entries().data(), u8"SubsurfaceProfileBuffer",
				u8"SubsurfaceProfileUpload", u8"SubsurfaceProfileUploadPublish", u8"SubsurfaceProfileStaging");
		}
		// 核は(プロファイルの拡散距離, タップ数, 裾切り)で決まる。表か裾切りが変わったら作り直す。
		if (_kernelGpu.buffer.IsValid() && (tableDirty || maxRadiusU != _kernelMaxRadiusU))
		{
			_kernelMaxRadiusU = maxRadiusU;
			BuildSubsurfaceKernels(_table.Entries(), maxRadiusU, _kernels);
			Upload(graph, _kernelGpu, _kernels.data(), u8"SubsurfaceKernelBuffer",
				u8"SubsurfaceKernelUpload", u8"SubsurfaceKernelUploadPublish", u8"SubsurfaceKernelStaging");
		}
	}

	void SubsurfaceProfileBuffer::Upload(RenderGraph& graph, GpuTable& table, const void* data, const char8_t* name,
		const char8_t* uploadPassName, const char8_t* publishPassName, const char8_t* stagingName)
	{
		++table.uploadCount;
		// staging リング(MaxFramesInFlight 周期 = BeginFrame のフェンスで再利用安全)。
		table.stagingCursor = (table.stagingCursor + 1) % rhi::MaxFramesInFlight;
		rhi::BufferHandle& staging{ table.staging[table.stagingCursor] };
		if (!staging.IsValid())
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = table.bytes;
			desc.usage = rhi::BufferUsage::CopySrc;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = stagingName;
			staging = _device.CreateBuffer(desc);
		}
		std::memcpy(_device.GetMappedAddress(staging), data, table.bytes);

		if (table.trackedGraphId != graph.Id())
		{
			table.trackedGraphId = graph.Id();
			table.trackedHandle = graph.ImportBuffer(name, table.buffer, _device.GetBufferDesc(table.buffer),
				table.access, kProfileSteadyAccess);
			table.access = kProfileSteadyAccess;
		}
		const RGBufferHandle dst{ table.trackedHandle };
		struct UploadPassData final
		{
			RGBufferWriteAccess dst{};
		};
		graph.AddComputePass<UploadPassData>(uploadPassName,
			[&](ComputePassBuilder& builder, UploadPassData& passData)
			{
				passData.dst = builder.Write(dst, rhi::PipelineAccess::CopyDst);
			},
			[stagingBuffer = staging, bytes = table.bytes](
				const RenderGraphRegistry& registry, const UploadPassData& passData, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(registry.GetBuffer(passData.dst), 0, stagingBuffer, 0, bytes);
			});

		// 順序づけ専用パス: 読み手はパス定数の SRV index 経由で直読みし Read を宣言しないので、ここで SRV への遷移を確定する。
		struct PublishPassData final
		{
			RGBufferReadAccess src{};
		};
		graph.AddComputePass<PublishPassData>(publishPassName,
			[&](ComputePassBuilder& builder, PublishPassData& passData)
			{
				passData.src = builder.Read(dst, kProfileSteadyAccess);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const PublishPassData&, rhi::CommandContext&) {});
	}

	uint32_t SubsurfaceProfileBuffer::SrvIndex() const
	{
		return (_tableGpu.buffer.IsValid() && _tableGpu.uploadCount > 0)
			? _device.GetSrvIndex(_tableGpu.buffer) : rhi::InvalidBindlessIndex;
	}

	uint32_t SubsurfaceProfileBuffer::KernelSrvIndex() const
	{
		return (_kernelGpu.buffer.IsValid() && _kernelGpu.uploadCount > 0)
			? _device.GetSrvIndex(_kernelGpu.buffer) : rhi::InvalidBindlessIndex;
	}
}
