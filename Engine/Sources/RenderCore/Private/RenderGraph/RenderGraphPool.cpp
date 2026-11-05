#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/NarrowCast.h>
#include <ZnCore/Strings/String.h>
#include <algorithm>
#include <offsetAllocator.hpp>
#include <cstdint>
#include <memory>

namespace zen
{
	namespace
	{
		[[nodiscard]] bool DescMatches(const rhi::TextureDesc& a, const rhi::TextureDesc& b)
		{
			return a.width == b.width
				&& a.height == b.height
				&& a.depthOrArraySize == b.depthOrArraySize
				&& a.format == b.format
				&& a.numMipLevels == b.numMipLevels
				&& a.numSamples == b.numSamples
				&& a.dimension == b.dimension
				&& a.usage == b.usage
				&& a.srgb == b.srgb;
		}

		[[nodiscard]] bool DescMatches(const rhi::BufferDesc& a, const rhi::BufferDesc& b)
		{
			return a.sizeInBytes == b.sizeInBytes
				&& a.usage == b.usage
				&& a.memory == b.memory;
		}

		[[nodiscard]] constexpr uint64_t RenderGraphPoolAlignUp(uint64_t value, uint64_t alignment)
		{
			return (value + alignment - 1) & ~(alignment - 1);
		}
	}

	RenderGraphResourcePool::RenderGraphResourcePool(rhi::Device& device)
		: _device{ device }
	{
	}

	RenderGraphResourcePool::~RenderGraphResourcePool()
	{
		for (const PlacedTextureEntry& entry : _placedTextures)
		{
			_device.DestroyTexture(entry.handle);
		}
		for (const TransientHeap& heap : _heaps)
		{
			if (heap.IsLive())
			{
				_device.DestroyHeap(heap.heap);
			}
		}
		for (const BufferEntry& entry : _buffers)
		{
			_device.DestroyBuffer(entry.handle);
		}
	}

	RenderGraphResourcePool::TransientTexture RenderGraphResourcePool::AcquireTexture(const rhi::TextureDesc& desc, const char8_t* name)
	{
		const rhi::MemoryRequirements requirements{ _device.GetTextureMemoryRequirements(desc) };

		// ページ単位で割り当てる。64KB超のアライメント(MSAA等)は余分に確保してオフセットを揃える。
		uint64_t numPages{ RenderGraphPoolAlignUp(requirements.sizeInBytes, PageSizeInBytes) / PageSizeInBytes };
		if (requirements.alignment > PageSizeInBytes)
		{
			numPages += requirements.alignment / PageSizeInBytes;
		}

		uint16_t heapIndex{ 0xFFFF };
		OffsetAllocator::Allocation allocation{};
		for (uint16_t i{ 0 }; i < _heaps.size(); ++i)
		{
			if (!_heaps[i].IsLive())
			{
				continue;
			}
			allocation = _heaps[i].allocator->allocate(NarrowCast<uint32_t>(numPages));
			if (allocation.offset != OffsetAllocator::Allocation::NO_SPACE)
			{
				heapIndex = i;
				break;
			}
		}

		if (heapIndex == 0xFFFF)
		{
			// 既存ヒープに空きがないので新しいヒープを作る(破棄済みスロットがあれば再利用 = index を増やし続けない)。
			// 中身は RT/UAV なので常駐優先度 High(VRAM 不足時に退避されると全パスが PCIe 越しの読み書きになる)。
			const uint32_t heapPages{ (std::max)(DefaultHeapPages, NarrowCast<uint32_t>(numPages)) };
			const rhi::HeapHandle heap{ _device.CreateHeap(static_cast<uint64_t>(heapPages) * PageSizeInBytes,
				rhi::ResidencyPriority::High, u8"RenderGraphTransientHeap") };
			ZEN_ASSERT(heap.IsValid());

			const auto freeSlot{ std::find_if(_heaps.begin(), _heaps.end(), [](const TransientHeap& h) { return !h.IsLive(); }) };
			heapIndex = NarrowCast<uint16_t>(freeSlot != _heaps.end() ? freeSlot - _heaps.begin() : _heaps.size());
			if (freeSlot == _heaps.end())
			{
				_heaps.emplace_back();
			}
			TransientHeap& newHeap{ _heaps[heapIndex] };
			newHeap = TransientHeap{}; // アクセス履歴も白紙(新しいメモリなので先行アクセスは無い)
			newHeap.heap = heap;
			newHeap.allocator = std::make_unique<OffsetAllocator::Allocator>(heapPages);
			newHeap.sizeInPages = heapPages;

			allocation = newHeap.allocator->allocate(NarrowCast<uint32_t>(numPages));
			ZEN_ASSERT(allocation.offset != OffsetAllocator::Allocation::NO_SPACE);
		}

		TransientHeap& heap{ _heaps[heapIndex] };
		++heap.liveAllocations;
		heap.usedThisFrame = true;
		heap.usedPages += NarrowCast<uint32_t>(numPages);
		heap.peakPagesThisFrame = (std::max)(heap.peakPagesThisFrame, heap.usedPages);
		const uint64_t offsetInBytes{ RenderGraphPoolAlignUp(static_cast<uint64_t>(allocation.offset) * PageSizeInBytes, requirements.alignment) };

		// 診断用にこの取得を記録する(論理リソース単位。見出しのキャッシュとは別)。
		{
			const StringView nameView{ name != nullptr ? StringView{ name } : StringView{} };
			FrameAcquisitionLog& log{ _thisFrameAcquisitions };
			log.entries.push_back(FrameAcquisition{
				.nameOffset = NarrowCast<uint32_t>(log.nameChars.size()),
				.nameLength = NarrowCast<uint32_t>(nameView.size()),
				.heapIndex = heapIndex,
				.offsetInBytes = offsetInBytes,
				.sizeInBytes = requirements.sizeInBytes });
			log.nameChars.insert(log.nameChars.end(), nameView.begin(), nameView.end());
		}

		// 割り当てIDを発行する。
		uint32_t allocationId;
		if (!_freeAllocationIds.empty())
		{
			allocationId = _freeAllocationIds.back();
			_freeAllocationIds.pop_back();
		}
		else
		{
			allocationId = NarrowCast<uint32_t>(_allocations.size());
			_allocations.emplace_back();
		}
		_allocations[allocationId] = TextureAllocation{ .heapIndex = heapIndex, .allocation = allocation,
			.numPages = NarrowCast<uint32_t>(numPages), .active = true };

		// このメモリの先行アクセス(今フレームの解放済みリソース + 前フレーム以前)。
		// 範囲単位ではなくヒープ単位の和集合なので保守的だが、常に安全。
		const rhi::PipelineAccess aliasingBefore{ heap.frameAccessUnion | heap.lastFrameAccessUnion };

		// 今グラフ内でこの割り当てとページ範囲が重なる解放のうち、キューごとに最後のバッチ(同じヒープの別範囲は含めない)。
		// バッチ index は単調(後の解放ほど大きい)なので最大値 = 「最後に解放したバッチ」。
		uint16_t releaseBatch[2]{ 0xFFFF, 0xFFFF };
		const uint32_t firstPage{ allocation.offset };
		const uint32_t lastPageExclusive{ firstPage + NarrowCast<uint32_t>(numPages) };
		for (const ReleasedRange& released : _releasedRanges)
		{
			if (released.heapIndex != heapIndex
				|| released.firstPage >= lastPageExclusive || firstPage >= released.firstPage + released.numPages)
			{
				continue;
			}
			uint16_t& slot{ releaseBatch[released.queue == rhi::CommandQueueType::Compute ? 1 : 0] };
			slot = (slot == 0xFFFF) ? released.batchIndex : (std::max)(slot, released.batchIndex);
		}

		return TransientTexture
		{
			.handle = GetOrCreatePlacedTexture(desc, name, heapIndex, offsetInBytes, requirements.sizeInBytes),
			.aliasingBefore = aliasingBefore,
			.allocationId = allocationId,
			.releaseBatch = { releaseBatch[0], releaseBatch[1] },
			.heapIndex = heapIndex,
			.offsetInBytes = offsetInBytes,
			.sizeInBytes = requirements.sizeInBytes
		};
	}

	void RenderGraphResourcePool::ResetReleaseBatches()
	{
		_releasedRanges.clear(); // 容量は残す(定常状態で確保しない)
	}

	rhi::TextureHandle RenderGraphResourcePool::GetOrCreatePlacedTexture(const rhi::TextureDesc& desc, const char8_t* name, uint16_t heapIndex,
		uint64_t offsetInBytes, const uint64_t sizeInBytes)
	{
		for (PlacedTextureEntry& entry : _placedTextures)
		{
			if (entry.heapIndex == heapIndex && entry.offsetInBytes == offsetInBytes && DescMatches(entry.desc, desc))
			{
				entry.framesSinceUse = 0;
				return entry.handle;
			}
		}

		rhi::TextureCreateDesc createDesc{};
		static_cast<rhi::TextureDesc&>(createDesc) = desc;
		createDesc.debugName = name;

		const rhi::TextureHandle handle{ _device.CreateTexture(createDesc, _heaps[heapIndex].heap, offsetInBytes) };
		ZEN_ASSERT(handle.IsValid());

		_placedTextures.push_back(PlacedTextureEntry
			{
				.desc = desc,
				.heapIndex = heapIndex,
				.offsetInBytes = offsetInBytes,
				.handle = handle,
				.framesSinceUse = 0,
				.sizeInBytes = sizeInBytes,
				.name = String{ name != nullptr ? name : u8"" }
			});
		return handle;
	}

	void RenderGraphResourcePool::ReleaseTexture(uint32_t allocationId, rhi::PipelineAccess accessUnion,
		const rhi::CommandQueueType releaseQueue, const uint16_t releaseBatchIndex)
	{
		ZEN_EXPECTS(allocationId < _allocations.size() && _allocations[allocationId].active);
		TextureAllocation& textureAllocation{ _allocations[allocationId] };

		TransientHeap& heap{ _heaps[textureAllocation.heapIndex] };
		heap.allocator->free(textureAllocation.allocation);
		ZEN_ASSERT(heap.liveAllocations > 0);
		--heap.liveAllocations;
		ZEN_ASSERT(heap.usedPages >= textureAllocation.numPages);
		heap.usedPages -= textureAllocation.numPages;
		heap.frameAccessUnion |= accessUnion;
		if (releaseBatchIndex != 0xFFFF)
		{
			// 範囲(ページ)付きで積む。後続の Acquire が重なる範囲だけを releaseBatch として受け取る。
			_releasedRanges.push_back(ReleasedRange
				{
					.heapIndex = textureAllocation.heapIndex,
					.firstPage = textureAllocation.allocation.offset,
					.numPages = textureAllocation.numPages,
					.queue = releaseQueue,
					.batchIndex = releaseBatchIndex,
				});
		}

		textureAllocation.active = false;
		_freeAllocationIds.push_back(allocationId);
	}

	RenderGraphResourcePool::AcquiredBuffer RenderGraphResourcePool::AcquireBuffer(const rhi::BufferDesc& desc, const char8_t* name)
	{
		for (BufferEntry& entry : _buffers)
		{
			if (!entry.inUse && DescMatches(entry.desc, desc))
			{
				entry.inUse = true;
				entry.framesSinceUse = 0;
				return AcquiredBuffer{ .handle = entry.handle, .lastAccess = entry.lastAccess };
			}
		}

		rhi::BufferDesc createDesc{ desc };
		createDesc.debugName = name;

		const rhi::BufferHandle handle{ _device.CreateBuffer(createDesc) };
		ZEN_ASSERT(handle.IsValid());

		_buffers.push_back(BufferEntry
			{
				.desc = desc,
				.handle = handle,
				.lastAccess = rhi::PipelineAccess::Undefined,
				.framesSinceUse = 0,
				.inUse = true,
				.name = String{ name != nullptr ? name : u8"" }
			});
		return AcquiredBuffer{ .handle = handle, .lastAccess = rhi::PipelineAccess::Undefined };
	}

	void RenderGraphResourcePool::ReleaseBuffer(rhi::BufferHandle handle, rhi::PipelineAccess lastAccess)
	{
		for (BufferEntry& entry : _buffers)
		{
			if (entry.handle == handle)
			{
				ZEN_ASSERT(entry.inUse);
				entry.inUse = false;
				entry.lastAccess = lastAccess;
				return;
			}
		}
		ZEN_ASSERT_NOENTRY(); // プール外のハンドルが返却された。
	}

	bool RenderGraphResourcePool::NoteReadBeforeWriteTransient(const char8_t* name)
	{
		const StringView view{ name != nullptr ? StringView{ name } : StringView{ u8"<unknown>" } };
		for (const String& warned : _warnedReadBeforeWriteTransients)
		{
			if (warned == view)
			{
				return false;
			}
		}
		_warnedReadBeforeWriteTransients.emplace_back(view);
		return true;
	}

	void RenderGraphResourcePool::EndFrame()
	{
		// 取得の記録を「直近に終わったフレーム」へ回す(clear は容量を残す = 定常状態で確保しない)。
		std::swap(_thisFrameAcquisitions, _lastFrameAcquisitions);
		_thisFrameAcquisitions.entries.clear();
		_thisFrameAcquisitions.nameChars.clear();

		// アクセス履歴を繰り越す(累積。保守的だが安全で安定)。
		for (TransientHeap& heap : _heaps)
		{
			heap.lastFrameAccessUnion |= heap.frameAccessUnion;
			heap.frameAccessUnion = rhi::PipelineAccess::Undefined;
		}

		// 一定フレーム使われなかったPlacedテクスチャを破棄する(RHI側でGPU完了まで遅延解放される)。
		std::erase_if(_placedTextures, [this](PlacedTextureEntry& entry)
			{
				if (++entry.framesSinceUse < FramesUntilEviction)
				{
					return false;
				}
				_device.DestroyTexture(entry.handle);
				return true;
			});

		std::erase_if(_buffers, [this](BufferEntry& entry)
			{
				if (entry.inUse)
				{
					return false;
				}
				if (++entry.framesSinceUse < FramesUntilEviction)
				{
					return false;
				}
				_device.DestroyBuffer(entry.handle);
				return true;
			});

		// 割り当ての無いフレームが続いたヒープを破棄する(RHI 側で GPU 完了まで遅延解放される)。
		// 例: 窓を大きな解像度へリサイズ → 新ヒープが増える → 戻しても残り続けて VRAM 予算を圧迫する、を防ぐ。
		for (uint16_t heapIndex{ 0 }; heapIndex < _heaps.size(); ++heapIndex)
		{
			TransientHeap& heap{ _heaps[heapIndex] };
			if (!heap.IsLive())
			{
				continue;
			}
			const bool used{ heap.usedThisFrame || heap.liveAllocations > 0 };
			heap.usedThisFrame = false;
			// ピークは「直近に終わったフレーム」の値として残し、次のフレームは生き残っている割り当てから数え始める。
			heap.peakPagesLastFrame = heap.peakPagesThisFrame;
			heap.peakPagesThisFrame = heap.usedPages;
			heap.idleFrames = used ? 0 : heap.idleFrames + 1;
			if (heap.idleFrames < FramesUntilHeapRelease)
			{
				continue;
			}

			// このヒープ上の Placed テクスチャ(通常は FramesUntilEviction で既に消えている)を先に破棄する。
			std::erase_if(_placedTextures, [this, heapIndex](const PlacedTextureEntry& entry)
				{
					if (entry.heapIndex != heapIndex)
					{
						return false;
					}
					_device.DestroyTexture(entry.handle);
					return true;
				});
			_device.DestroyHeap(heap.heap);
			heap = TransientHeap{};
		}
	}

	RenderGraphResourcePool::MemoryStats RenderGraphResourcePool::CollectMemoryStats() const
	{
		MemoryStats stats{};
		stats.framesUntilHeapRelease = FramesUntilHeapRelease;
		stats.framesUntilEviction = FramesUntilEviction;
		for (uint32_t heapIndex{ 0 }; heapIndex < _heaps.size(); ++heapIndex)
		{
			const TransientHeap& heap{ _heaps[heapIndex] };
			if (!heap.IsLive())
			{
				continue;
			}
			stats.heaps.push_back(HeapMemoryStats{
				.heapIndex = heapIndex,
				.sizeBytes = static_cast<uint64_t>(heap.sizeInPages) * PageSizeInBytes,
				.peakUsedBytes = static_cast<uint64_t>(heap.peakPagesLastFrame) * PageSizeInBytes,
				.liveAllocations = heap.liveAllocations,
				.idleFrames = heap.idleFrames });
		}
		stats.textures.reserve(_lastFrameAcquisitions.entries.size());
		for (const FrameAcquisition& acquisition : _lastFrameAcquisitions.entries)
		{
			stats.textures.push_back(TransientTextureMemoryStats{
				.name = String{ StringView{ _lastFrameAcquisitions.nameChars.data() + acquisition.nameOffset, acquisition.nameLength } },
				.heapIndex = acquisition.heapIndex,
				.offsetInBytes = acquisition.offsetInBytes,
				.sizeBytes = acquisition.sizeInBytes });
		}
		stats.placedTextures.reserve(_placedTextures.size());
		for (const PlacedTextureEntry& entry : _placedTextures)
		{
			stats.placedTextures.push_back(PlacedTextureMemoryStats{
				.name = entry.name,
				.heapIndex = entry.heapIndex,
				.offsetInBytes = entry.offsetInBytes,
				.sizeBytes = entry.sizeInBytes,
				.framesSinceUse = entry.framesSinceUse });
		}
		stats.buffers.reserve(_buffers.size());
		for (const BufferEntry& entry : _buffers)
		{
			stats.buffers.push_back(BufferMemoryStats{
				.name = entry.name,
				.sizeBytes = entry.desc.sizeInBytes,
				.inUse = entry.inUse,
				.framesSinceUse = entry.framesSinceUse });
		}
		return stats;
	}

	uint32_t RenderGraphResourcePool::DebugLiveHeapCount() const noexcept
	{
		return static_cast<uint32_t>(std::count_if(_heaps.begin(), _heaps.end(),
			[](const TransientHeap& heap) { return heap.IsLive(); }));
	}

	uint32_t RenderGraphResourcePool::DebugInUseBufferCount() const noexcept
	{
		return static_cast<uint32_t>(std::count_if(_buffers.begin(), _buffers.end(),
			[](const BufferEntry& entry) { return entry.inUse; }));
	}
}
