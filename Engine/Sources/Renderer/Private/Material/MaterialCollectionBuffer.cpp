#include <ZnRenderer/MaterialCollectionBuffer.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstring>

namespace zen
{
	namespace
	{
		// 読み側の全アクセス(MaterialSystem と同じ: G-Buffer/シャドウ PS / VisBuffer リゾルブ / パストレーサ CS)。
		constexpr rhi::PipelineAccess kCollectionSteadyAccess{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
		constexpr size_t kRegisterBytes{ 16 };
		constexpr size_t kCapacityBytes{ static_cast<size_t>(kMaterialCollectionMaxRegisters) * kRegisterBytes };
	}

	MaterialCollectionBuffer::MaterialCollectionBuffer(rhi::Device& device)
		: _device{ device }
	{
		// 固定容量で先に作る = SRV index が以後変わらない(パラメータブロックへ焼き込める前提)。
		_registers.assign(static_cast<size_t>(kMaterialCollectionMaxRegisters) * 4, 0.0f);
		rhi::BufferDesc desc{};
		desc.sizeInBytes = kCapacityBytes;
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::GpuOnly;
		desc.debugName = u8"MaterialCollectionBuffer";
		_buffer = _device.CreateBuffer(desc);
	}

	MaterialCollectionBuffer::~MaterialCollectionBuffer()
	{
		if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
		for (Staging& staging : _staging)
		{
			if (staging.buffer.IsValid()) { _device.DestroyBuffer(staging.buffer); }
		}
	}

	uint32_t MaterialCollectionBuffer::Allocate(const uint32_t registerCount)
	{
		if (registerCount == 0 || _allocated + registerCount > kMaterialCollectionMaxRegisters)
		{
			return kInvalidRegister;
		}
		const uint32_t base{ _allocated };
		_allocated += registerCount;
		return base;
	}

	void MaterialCollectionBuffer::Write(const uint32_t baseRegister, const Span<const float> values)
	{
		if (baseRegister >= _allocated)
		{
			return;
		}
		const size_t available{ static_cast<size_t>(_allocated - baseRegister) * 4 };
		const size_t count{ (std::min)(values.size(), available) };
		if (count == 0)
		{
			return;
		}
		float* const destination{ _registers.data() + static_cast<size_t>(baseRegister) * 4 };
		if (std::memcmp(destination, values.data(), count * sizeof(float)) != 0)
		{
			++_valueChangeSerial; // 値が変わった(同じ値の書き直しは影のキャッシュを汚さない。GPU へは従来どおり写す)
		}
		std::memcpy(destination, values.data(), count * sizeof(float));
		const uint32_t end{ baseRegister + static_cast<uint32_t>((count + 3) / 4) };
		_dirtyBegin = (std::min)(_dirtyBegin, baseRegister);
		_dirtyEnd = (std::max)(_dirtyEnd, end);
	}

	void MaterialCollectionBuffer::Flush(RenderGraph& graph)
	{
		if (!_buffer.IsValid() || _dirtyBegin >= _dirtyEnd)
		{
			return;
		}
		const size_t dstOffset{ static_cast<size_t>(_dirtyBegin) * kRegisterBytes };
		const size_t bytes{ static_cast<size_t>(_dirtyEnd - _dirtyBegin) * kRegisterBytes };
		_dirtyBegin = 0xFFFFFFFFu;
		_dirtyEnd = 0;

		// staging リング(MaxFramesInFlight 周期 = BeginFrame のフェンスで再利用安全)。容量は固定(全量分)。
		_stagingCursor = (_stagingCursor + 1) % rhi::MaxFramesInFlight;
		Staging& staging{ _staging[_stagingCursor] };
		if (!staging.buffer.IsValid())
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = kCapacityBytes;
			desc.usage = rhi::BufferUsage::CopySrc;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = u8"MaterialCollectionStaging";
			staging.buffer = _device.CreateBuffer(desc);
		}
		std::memcpy(static_cast<std::byte*>(_device.GetMappedAddress(staging.buffer)) + dstOffset,
			reinterpret_cast<const std::byte*>(_registers.data()) + dstOffset, bytes);

		const RGBufferHandle dst{ TrackedHandle(graph) };
		struct UploadPassData final
		{
			RGBufferWriteAccess dst{};
		};
		graph.AddComputePass<UploadPassData>(u8"MaterialCollectionUpload",
			[&](ComputePassBuilder& builder, UploadPassData& data)
			{
				data.dst = builder.Write(dst, rhi::PipelineAccess::CopyDst);
			},
			[stagingBuffer = staging.buffer, dstOffset, bytes](
				const RenderGraphRegistry& registry, const UploadPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(registry.GetBuffer(data.dst), dstOffset, stagingBuffer, dstOffset, bytes);
			});

		// 順序づけ専用パス(MaterialSystem::Flush と同じ理由: 読み手は DrawPacket 経由で直読みし Read を宣言しない)。
		struct PublishPassData final
		{
			RGBufferReadAccess src{};
		};
		graph.AddComputePass<PublishPassData>(u8"MaterialCollectionUploadPublish",
			[&](ComputePassBuilder& builder, PublishPassData& data)
			{
				data.src = builder.Read(dst, kCollectionSteadyAccess);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const PublishPassData&, rhi::CommandContext&) {});
	}

	uint32_t MaterialCollectionBuffer::SrvIndex() const
	{
		return _buffer.IsValid() ? _device.GetSrvIndex(_buffer) : rhi::InvalidBindlessIndex;
	}

	RGBufferHandle MaterialCollectionBuffer::TrackedHandle(RenderGraph& graph) const
	{
		if (!_buffer.IsValid())
		{
			return RGBufferHandle{};
		}
		if (_trackedGraphId != graph.Id())
		{
			_trackedGraphId = graph.Id();
			_trackedHandle = graph.ImportBuffer(u8"MaterialCollectionBuffer", _buffer, _device.GetBufferDesc(_buffer),
				_bufferAccess, kCollectionSteadyAccess);
			_bufferAccess = kCollectionSteadyAccess;
		}
		return _trackedHandle;
	}
}
