#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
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

	void MaterialSystem::ReleaseBlock(const uint32_t offset, const uint32_t size)
	{
		const uint32_t aligned{ (size + 15u) & ~15u };
		if (aligned == 0 || static_cast<size_t>(offset) + aligned > ((_blob.size() + 15) & ~size_t{ 15 }) || (offset % 16u) != 0)
		{
			return; // 範囲外・不整列(登録していない枠)は無視
		}
		_freeBlocks.push_back(FreeBlock{ offset, aligned });
	}

	size_t MaterialSystem::FreeBytes() const noexcept
	{
		size_t bytes{ 0 };
		for (const FreeBlock& block : _freeBlocks)
		{
			bytes += block.size;
		}
		return bytes;
	}

	uint32_t MaterialSystem::RegisterBlock(Span<const std::byte> block)
	{
		// 返った空きに収まれば使う(first fit。余りは空きに残す)。書き換えは UpdateBlock と同じ経路で GPU へ届く。
		const uint32_t needed{ (static_cast<uint32_t>(block.size()) + 15u) & ~15u };
		for (size_t index{ 0 }; needed > 0 && index < _freeBlocks.size(); ++index)
		{
			FreeBlock& free{ _freeBlocks[index] };
			if (free.size < needed)
			{
				continue;
			}
			const uint32_t offset{ free.offset };
			if (free.size == needed)
			{
				_freeBlocks.erase(_freeBlocks.begin() + static_cast<std::ptrdiff_t>(index));
			}
			else
			{
				free.offset += needed;
				free.size -= needed;
			}
			if (static_cast<size_t>(offset) + block.size() > _blob.size())
			{
				_blob.resize(static_cast<size_t>(offset) + block.size()); // 末尾の整列の余白へ入った場合
			}
			(void)UpdateBlock(offset, block);
			return offset;
		}

		// 各ブロックは 16B 境界へ揃える(Load<T> のアライメント要求と、部分コピーの単位)。
		const size_t aligned{ (_blob.size() + 15) & ~size_t{ 15 } };
		_blob.resize(aligned);

		const uint32_t offset{ static_cast<uint32_t>(_blob.size()) };
		_blob.insert(_blob.end(), block.begin(), block.end());
		_blockRevisions[offset] = ++_revision;
		return offset;
	}

	bool MaterialSystem::UpdateBlock(const uint32_t offset, const Span<const std::byte> block)
	{
		if (block.empty() || static_cast<size_t>(offset) + block.size() > _blob.size())
		{
			return false;
		}
		std::memcpy(_blob.data() + offset, block.data(), block.size());
		_dirtyBegin = (std::min)(_dirtyBegin, static_cast<size_t>(offset));
		_blockRevisions[offset] = ++_revision;
		return true;
	}

	uint32_t MaterialSystem::Register(const GpuMaterial& record)
	{
		return RegisterBlock(Span<const std::byte>{ reinterpret_cast<const std::byte*>(&record), sizeof(record) });
	}

	void MaterialSystem::Flush(RenderGraph& graph)
	{
		// ここまでの書き換えは下のコピーで GPU へ届く(差分 0 で早期に戻る場合も、既に届いている)。
		_flushedRevision = _revision;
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
			_trackedGraphId = 0;                             // 旧バッファの追跡は無効(同一グラフ内で再生成しても再 import)
			fullUpload = true;
		}

		// 差分 = 前回 Flush 以降の追記分 + in-place 書き換え(UpdateBlock)の最小位置から末尾まで。成長時のみ全量。
		const size_t dstOffset{ fullUpload ? 0 : (std::min)(_uploadedBytes, _dirtyBegin) };
		_dirtyBegin = SIZE_MAX;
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

		// ---- copy パス。永続バッファの追跡ハンドル(1 グラフ 1 import)へ CopyDst で書く。 ----
		const RGBufferHandle dst{ TrackedHandle(graph) };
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

		// ---- 順序づけ専用パス。draw list 経由の読み手(多数のノードが DrawPacket の index で直読み)は
		//      個別に Read を宣言しないため、ここで読み側アクセスを宣言して CopyDst→SRV 遷移を
		//      copy 直後に確定させる(宣言が無いとエピローグまで遅れ、同一フレームの描画と競合する)。
		//      SideEffect で cull されない。record は何もしない。 ----
		struct PublishPassData final
		{
			RGBufferReadAccess src{};
		};
		graph.AddComputePass<PublishPassData>(u8"MaterialUploadPublish",
			[&](ComputePassBuilder& builder, PublishPassData& data)
			{
				data.src = builder.Read(dst, kSteadyAccess);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const PublishPassData&, rhi::CommandContext&) {});
	}

	RGBufferHandle MaterialSystem::TrackedHandle(RenderGraph& graph) const
	{
		if (!_buffer.IsValid())
		{
			return RGBufferHandle{};
		}
		if (_trackedGraphId != graph.Id())
		{
			_trackedGraphId = graph.Id();
			_trackedHandle = graph.ImportBuffer(u8"MaterialSystemBuffer", _buffer, _device.GetBufferDesc(_buffer),
				_bufferAccess, kSteadyAccess);
			_bufferAccess = kSteadyAccess;
		}
		return _trackedHandle;
	}

	uint32_t MaterialSystem::BufferSrvIndex() const
	{
		return _buffer.IsValid() ? _device.GetSrvIndex(_buffer) : rhi::InvalidBindlessIndex;
	}

	uint32_t DeclareMaterialBufferRead(RenderGraphBuilder& builder, const MaterialBufferRef& ref)
	{
		if (!ref.IsValid())
		{
			return rhi::InvalidBindlessIndex;
		}
		// async compute のパスはコンピュートキュー互換のアクセスしか宣言できない(定常マスクの SrvPixel が非互換)。
		(void)builder.Read(ref.handle, builder.IsAsyncCompute() ? rhi::PipelineAccess::SrvCompute : kSteadyAccess);
		return ref.srvIndex;
	}
}
