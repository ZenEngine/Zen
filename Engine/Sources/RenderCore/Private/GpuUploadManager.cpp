#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <cstring>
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

		// 密に詰まった入力行を 256B 行ピッチのステージングレイアウトへ整形する(BC 系はブロック行)。
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(dst, mipLevel) };
		ZEN_EXPECTS(data.size() == layout.rowSizeInBytes * layout.numRows);

		const StagingAllocation staging{ Allocate(layout.totalBytes, kTexturePlacementAlignment) };
		for (uint32_t row{ 0 }; row < layout.numRows; ++row)
		{
			std::memcpy(staging.cpuAddress + static_cast<size_t>(row) * layout.rowPitchInBytes,
				data.data() + static_cast<size_t>(row) * layout.rowSizeInBytes, layout.rowSizeInBytes);
		}

		PendingTextureCopy copy{};
		copy.pageIndex = staging.pageIndex;
		copy.stagingOffset = staging.offset;
		copy.dst = dst;
		copy.mipLevel = mipLevel;
		copy.arraySlice = arraySlice;
		_pendingTextures.push_back(copy);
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
		std::vector<rhi::TextureHandle> uniqueTextures;
		for (const PendingTextureCopy& copy : _pendingTextures)
		{
			bool seen{ false };
			for (const rhi::TextureHandle& handle : uniqueTextures)
			{
				seen = seen || handle == copy.dst;
			}
			if (!seen)
			{
				uniqueTextures.push_back(copy.dst);
			}
		}
		for (const rhi::TextureHandle& texture : uniqueTextures)
		{
			commandContext->TextureLayoutBarrier(rhi::TextureBarrier
				{ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
		}
		for (const PendingTextureCopy& copy : _pendingTextures)
		{
			const Page* page{ _pages[copy.pageIndex].get() };
			ZEN_EXPECTS(page != nullptr && page->state == PageState::Active);
			commandContext->CopyBufferToTexture(copy.dst, copy.mipLevel, copy.arraySlice, page->buffer, copy.stagingOffset);
		}
		for (const rhi::TextureHandle& texture : uniqueTextures)
		{
			commandContext->TextureLayoutBarrier(rhi::TextureBarrier
				{ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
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
}
