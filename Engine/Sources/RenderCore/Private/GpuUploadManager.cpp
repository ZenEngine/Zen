#include <ZnRenderCore/GpuUploadManager.h>
#include <algorithm>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <cstring>
#include <vector> // std::erase_if
#include <utility>

namespace zen
{
	namespace
	{
		[[nodiscard]] constexpr uint64_t AlignUp(uint64_t value, uint64_t alignment)
		{
			return (value + alignment - 1) & ~(alignment - 1);
		}
	}

	GpuUploadManager::GpuUploadManager(rhi::Device& device)
		: _device{ device }
	{
	}

	GpuUploadManager::~GpuUploadManager()
	{
		ZEN_EXPECTS(_pending.empty() && _pendingTextures.empty()); // Flush 漏れ(積んだコピーが GPU へ届いていない)
		for (const std::unique_ptr<Page>& page : _pages)
		{
			if (page && page->buffer.IsValid())
			{
				_device.DestroyBuffer(page->buffer); // 遅延解放がフェンス完了まで生存を保証する
			}
		}
	}

	GpuUploadManager::StagingAllocation GpuUploadManager::Allocate(uint64_t sizeInBytes, uint64_t alignment)
	{
		// 1) 収まる Active ページを探す。
		for (uint32_t i{ 0 }; i < _pages.size(); ++i)
		{
			Page* page{ _pages[i].get() };
			if (page == nullptr || page->state != PageState::Active)
			{
				continue;
			}
			const uint64_t offset{ AlignUp(page->used, alignment) };
			if (offset + sizeInBytes <= page->capacity)
			{
				page->used = offset + sizeInBytes;
				std::byte* base{ static_cast<std::byte*>(_device.GetMappedAddress(page->buffer)) };
				return StagingAllocation{ i, offset, base + offset };
			}
		}

		// 2) Free のプールページを再利用する(規格サイズのみプールされる)。
		if (sizeInBytes <= kPageSizeBytes)
		{
			for (uint32_t i{ 0 }; i < _pages.size(); ++i)
			{
				Page* page{ _pages[i].get() };
				if (page == nullptr || page->state != PageState::Free || !page->pooled)
				{
					continue;
				}
				page->state = PageState::Active;
				page->used = sizeInBytes;
				std::byte* base{ static_cast<std::byte*>(_device.GetMappedAddress(page->buffer)) };
				return StagingAllocation{ i, 0, base };
			}
		}

		// 3) 新規ページ(規格超は専用の一時大型ページ。Retire 時に破棄される)。
		auto page{ std::make_unique<Page>() };
		page->pooled = sizeInBytes <= kPageSizeBytes;
		page->capacity = page->pooled ? kPageSizeBytes : sizeInBytes;
		page->used = sizeInBytes;
		page->state = PageState::Active;

		rhi::BufferDesc stagingDesc{};
		stagingDesc.sizeInBytes = page->capacity;
		stagingDesc.usage = rhi::BufferUsage::CopySrc;
		stagingDesc.memory = rhi::MemoryAccess::Upload;
		stagingDesc.debugName = u8"GpuUploadPage";
		page->buffer = _device.CreateBuffer(stagingDesc);
		std::byte* base{ static_cast<std::byte*>(_device.GetMappedAddress(page->buffer)) };

		// 破棄済み(nullptr)スロットを再利用してインデックスの安定を保つ。
		for (uint32_t i{ 0 }; i < _pages.size(); ++i)
		{
			if (_pages[i] == nullptr)
			{
				_pages[i] = std::move(page);
				return StagingAllocation{ i, 0, base };
			}
		}
		_pages.push_back(std::move(page));
		return StagingAllocation{ static_cast<uint32_t>(_pages.size() - 1), 0, base };
	}

	void GpuUploadManager::UploadBuffer(rhi::BufferHandle dst, uint64_t dstOffsetBytes, Span<const std::byte> data)
	{
		if (data.size() == 0)
		{
			return;
		}
		ZEN_EXPECTS(dst.IsValid());

		const StagingAllocation staging{ Allocate(data.size(), kAllocAlignment) };
		std::memcpy(staging.cpuAddress, data.data(), data.size());

		PendingCopy copy{};
		copy.pageIndex = staging.pageIndex;
		copy.stagingOffset = staging.offset;
		copy.dst = dst;
		copy.dstOffset = dstOffsetBytes;
		copy.size = data.size();
		// 用途は VB(vertex-pulling raw SRV)/ IB / パラメータバッファ。SrvPixel も含める:
		// VisBuffer リゾルブは PS で頂点バッファを vertex-pull し、Ocean params も PS が
		// ByteAddressBuffer で読むため(NonPixel だけでは PS 読みが形式上未同期)。
		copy.finalAccess = rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::IndexRead;
		_pending.push_back(copy);
	}

	void GpuUploadManager::UploadTexture(rhi::TextureHandle dst, uint32_t mipLevel, uint32_t arraySlice, Span<const std::byte> data)
	{
		if (data.size() == 0)
		{
			return;
		}
		ZEN_EXPECTS(dst.IsValid());

		// サブリソース全域 = 「mip × 1 スライス」の領域。初回アップロードなので遷移元は Undefined(内容破棄)。
		rhi::TextureCopyRegion region{};
		region.mipLevel = static_cast<uint8_t>(mipLevel);
		region.firstSlice = static_cast<uint16_t>(arraySlice);
		region.sliceCount = 1;
		UploadTextureRegion(dst, region, data, rhi::PipelineAccess::Undefined);
	}

	void GpuUploadManager::UploadTextureRegion(rhi::TextureHandle dst, const rhi::TextureCopyRegion& region,
		Span<const std::byte> data, rhi::PipelineAccess currentAccess)
	{
		if (data.size() == 0)
		{
			return;
		}
		ZEN_EXPECTS(dst.IsValid());

		// 領域のステージングレイアウト(行ピッチ 256 / スライス間隔 512)。入力は密な行の連続。
		const rhi::TextureDesc& desc{ _device.GetTextureDesc(dst) };
		const rhi::ResolvedTextureCopyRegion resolved{ rhi::ResolveTextureCopyRegion(desc, region) };
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(dst, region) };
		[[maybe_unused]] const uint64_t denseSlice{ layout.rowSizeInBytes * layout.numRows * resolved.depth }; // 検査だけに使う(Retail では検査が消える)
		ZEN_EXPECTS(data.size() == denseSlice * resolved.sliceCount);

		const StagingAllocation staging{ Allocate(layout.totalBytes, kTexturePlacementAlignment) };
		const std::byte* source{ data.data() };
		for (uint32_t slice{ 0 }; slice < resolved.sliceCount; ++slice)
		{
			for (uint32_t z{ 0 }; z < resolved.depth; ++z)
			{
				std::byte* const sliceBase{ staging.cpuAddress + slice * layout.slicePitchInBytes + z * layout.depthPitchInBytes };
				for (uint32_t row{ 0 }; row < layout.numRows; ++row)
				{
					std::memcpy(sliceBase + static_cast<size_t>(row) * layout.rowPitchInBytes, source, layout.rowSizeInBytes);
					source += layout.rowSizeInBytes;
				}
			}
		}

		PendingTextureCopy copy{};
		copy.pageIndex = staging.pageIndex;
		copy.stagingOffset = staging.offset;
		copy.dst = dst;
		copy.region = region;
		copy.beforeAccess = currentAccess;
		_pendingTextures.push_back(copy);
	}

	void GpuUploadManager::CancelPendingTexture(const rhi::TextureHandle dst)
	{
		if (!dst.IsValid())
		{
			return;
		}
		// 分割は無い(Flush は積まれた全要求を 1 回で流す)ので、未 Flush の要求を落とせば破棄済みハンドルは残らない。
		std::erase_if(_pendingTextures, [dst](const PendingTextureCopy& copy) { return copy.dst == dst; });
	}

	void GpuUploadManager::CancelPendingBuffer(const rhi::BufferHandle dst)
	{
		if (!dst.IsValid())
		{
			return;
		}
		std::erase_if(_pending, [dst](const PendingCopy& copy) { return copy.dst == dst; });
	}

	void GpuUploadManager::Flush()
	{
		if (_pending.empty() && _pendingTextures.empty())
		{
			return;
		}

		rhi::CommandContext* commandContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };

		// テクスチャのレイアウト遷移は**テクスチャ単位で 1 回ずつ**(同一テクスチャの複数サブリソースで
		// Undefined→CopyDst を二重に積まないよう重複排除する)。
		// 遷移元は全域アップロード(初回=Undefined で内容破棄)と部分更新(既存内容を残す=現在のアクセス)で
		// 異なる。同一テクスチャに両方が混ざったら Undefined を優先しない(部分更新の内容を壊さない)。
		struct TextureTransition final
		{
			rhi::TextureHandle texture{};
			rhi::PipelineAccess before{ rhi::PipelineAccess::Undefined };
		};
		std::vector<TextureTransition> uniqueTextures;
		for (const PendingTextureCopy& copy : _pendingTextures)
		{
			TextureTransition* found{ nullptr };
			for (TextureTransition& entry : uniqueTextures)
			{
				if (entry.texture == copy.dst)
				{
					found = &entry;
				}
			}
			if (found == nullptr)
			{
				uniqueTextures.push_back(TextureTransition{ .texture = copy.dst, .before = copy.beforeAccess });
			}
			else if (found->before == rhi::PipelineAccess::Undefined)
			{
				found->before = copy.beforeAccess;
			}
		}
		for (const TextureTransition& entry : uniqueTextures)
		{
			commandContext->TextureLayoutBarrier(rhi::TextureBarrier
				{ .texture = entry.texture, .before = entry.before, .after = rhi::PipelineAccess::CopyDst });
		}
		for (const PendingTextureCopy& copy : _pendingTextures)
		{
			const Page* page{ _pages[copy.pageIndex].get() };
			ZEN_EXPECTS(page != nullptr && page->state == PageState::Active);
			commandContext->CopyBufferToTexture(copy.dst, copy.region, page->buffer, copy.stagingOffset);
		}
		for (const TextureTransition& entry : uniqueTextures)
		{
			commandContext->TextureLayoutBarrier(rhi::TextureBarrier
				{ .texture = entry.texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
		}

		rhi::PipelineAccess finalAccessUnion{ rhi::PipelineAccess::Undefined };
		for (const PendingCopy& copy : _pending)
		{
			const Page* page{ _pages[copy.pageIndex].get() };
			ZEN_EXPECTS(page != nullptr && page->state == PageState::Active);
			commandContext->CopyBuffer(copy.dst, copy.dstOffset, page->buffer, copy.stagingOffset, copy.size);
			finalAccessUnion = finalAccessUnion | copy.finalAccess;
		}
		if (finalAccessUnion != rhi::PipelineAccess::Undefined)
		{
			commandContext->Barrier(rhi::PipelineAccess::CopyDst, finalAccessUnion);
		}

		rhi::CommandContext* contexts[]{ commandContext };
		const rhi::SyncPoint syncPoint{ _device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
		_pending.clear();
		_pendingTextures.clear();

		// Active ページを一括で InFlight へ(次の UploadBuffer は別ページから確保される)。
		for (const std::unique_ptr<Page>& page : _pages)
		{
			if (page && page->state == PageState::Active)
			{
				page->state = PageState::InFlight;
				page->lastUse = syncPoint;
			}
		}
	}

	void GpuUploadManager::RetireCompleted()
	{
		// Free のまま長く使われていないプールページを、下限枚数を残して破棄する(Free ページはどのコピーからも参照されない)。
		uint32_t pooledPages{ 0 };
		for (const std::unique_ptr<Page>& page : _pages)
		{
			pooledPages += (page != nullptr && page->pooled) ? 1u : 0u;
		}
		for (std::unique_ptr<Page>& page : _pages)
		{
			if (page == nullptr || !page->pooled)
			{
				continue;
			}
			if (page->state != PageState::Free)
			{
				page->idleRetires = 0;
				continue;
			}
			if (++page->idleRetires >= kIdleRetiresBeforeRelease && pooledPages > kMinPooledPages)
			{
				_device.DestroyBuffer(page->buffer); // 最後の使用はフェンス完了済み(Free)なので RHI の遅延解放で足りる
				page.reset();
				--pooledPages;
			}
		}

		for (std::unique_ptr<Page>& page : _pages)
		{
			if (page == nullptr || page->state != PageState::InFlight || !_device.IsSyncPointReached(page->lastUse))
			{
				continue;
			}
			if (page->pooled)
			{
				page->used = 0;
				page->state = PageState::Free;
			}
			else
			{
				// 規格外の一時大型ページはプールへ戻さず破棄(スロットは nullptr にして再利用)。
				_device.DestroyBuffer(page->buffer);
				page.reset();
			}
		}
	}

	uint32_t GpuUploadManager::DebugPageCount() const noexcept
	{
		return static_cast<uint32_t>(std::count_if(_pages.begin(), _pages.end(),
			[](const std::unique_ptr<Page>& page) { return page != nullptr; }));
	}
}
