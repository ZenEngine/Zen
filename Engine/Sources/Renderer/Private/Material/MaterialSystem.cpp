#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// 読み側の全アクセス(G-Buffer/シャドウ PS / VisBuffer リゾルブ / パストレーサ CS)。
		constexpr rhi::PipelineAccess kSteadyAccess{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
	}

	MaterialSystem::~MaterialSystem()
	{
		if (_buffer.IsValid()) { _device.DestroyBuffer(_buffer); }
		for (Staging& staging : _staging)
		{
			if (staging.buffer.IsValid()) { _device.DestroyBuffer(staging.buffer); }
		}
	}

	uint32_t MaterialSystem::RegisterBlock(Span<const std::byte> block)
	{
		// 各ブロックは 16B 境界へ揃える(Load<T> のアライメント要求と、部分コピーの単位)。
		const size_t aligned{ (_blob.size() + 15) & ~size_t{ 15 } };
		_blob.resize(aligned);

		const uint32_t offset{ static_cast<uint32_t>(_blob.size()) };
		_blob.insert(_blob.end(), block.begin(), block.end());
		return offset;
	}

	uint32_t MaterialSystem::Register(const GpuMaterial& record)
	{
		return RegisterBlock(Span<const std::byte>{ reinterpret_cast<const std::byte*>(&record), sizeof(record) });
	}

	void MaterialSystem::Flush(RenderGraph& graph)
	{
		if (_blob.empty())
		{
			return;
		}
		bool fullUpload{ false };
		if (_blob.size() > _capacityBytes)
		{
			// 成長: 再生成+全量(CPU の _blob が正本なので GPU 間コピー不要)。旧バッファは遅延解放
			// (in-flight フレームは安全)。SRV index は変わるため消費者は record 時 pull の規約。
			if (_buffer.IsValid())
			{
				_device.DestroyBuffer(_buffer);
				_buffer = {};
			}
			size_t newCapacity{ _capacityBytes == 0 ? 1024 : _capacityBytes * 2 };
			while (newCapacity < _blob.size())
			{
				newCapacity *= 2;
			}
			rhi::BufferDesc desc{};
			desc.sizeInBytes = newCapacity;
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"MaterialSystemBuffer";
			_buffer = _device.CreateBuffer(desc);
			_capacityBytes = newCapacity;
			_bufferAccess = rhi::PipelineAccess::Undefined; // 新規バッファ = 未使用
			fullUpload = true;
		}

		// append-only なので差分 = 前回 Flush 以降の追記分。成長時のみ全量。
		const size_t dstOffset{ fullUpload ? 0 : _uploadedBytes };
		const size_t bytes{ _blob.size() - dstOffset };
		if (bytes == 0)
		{
			return;
		}

		// ---- staging リングへ書く(スロットは MaxFramesInFlight 周期 = BeginFrame フェンスで再利用安全)。 ----
		_stagingCursor = (_stagingCursor + 1) % rhi::MaxFramesInFlight;
		Staging& staging{ _staging[_stagingCursor] };
		if (staging.capacityBytes < bytes)
		{
			if (staging.buffer.IsValid()) { _device.DestroyBuffer(staging.buffer); }
			rhi::BufferDesc desc{};
			desc.sizeInBytes = bytes + bytes / 2;
			desc.usage = rhi::BufferUsage::CopySrc;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = u8"MaterialSystemStaging";
			staging.buffer = _device.CreateBuffer(desc);
			staging.capacityBytes = static_cast<size_t>(desc.sizeInBytes);
		}
		std::memcpy(_device.GetMappedAddress(staging.buffer), _blob.data() + dstOffset, bytes);
		_uploadedBytes = _blob.size();

		// ---- copy パス。永続バッファを import し、CopyDst 宣言で前後の読みと順序づける
		//      (エピローグが finalAccess = 読み側アクセスへ戻す。TGpuSceneArray と同じ契約)。 ----
		const RGBufferHandle dst{ graph.ImportBuffer(u8"MaterialSystemBuffer", _buffer,
			_device.GetBufferDesc(_buffer), _bufferAccess, kSteadyAccess) };
		_bufferAccess = kSteadyAccess;
		struct UploadPassData final
		{
			RGBufferWriteAccess dst{};
		};
		graph.AddComputePass<UploadPassData>(u8"MaterialUpload",
			[&](ComputePassBuilder& builder, UploadPassData& data)
			{
				data.dst = builder.Write(dst, rhi::PipelineAccess::CopyDst);
			},
			[stagingBuffer = staging.buffer, dstOffset, bytes](
				const RenderGraphRegistry& registry, const UploadPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(registry.GetBuffer(data.dst), dstOffset, stagingBuffer, 0, bytes);
			});
	}

	uint32_t MaterialSystem::BufferSrvIndex() const
	{
		return _buffer.IsValid() ? _device.GetSrvIndex(_buffer) : rhi::InvalidBindlessIndex;
	}
}
