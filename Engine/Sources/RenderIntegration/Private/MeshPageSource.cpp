#include "MeshPageSource.h"
#include <ZnCore/Logging/Log.h>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshPageSource, Info, All);

	CookedMeshPageSource::CookedMeshPageSource(std::shared_ptr<TextureMipReader> reader, std::shared_ptr<AssetChunkSource> pages,
		std::u8string label)
		: _reader{ std::move(reader) }
		, _pages{ std::move(pages) }
		, _label{ std::move(label) }
	{
	}

	CookedMeshPageSource::~CookedMeshPageSource()
	{
		// 読み込み中の要求は読まずに終わらせる(要求が blob を持つので、読み込みスレッドが後から触っても安全)。
		for (auto& [page, request] : _requests)
		{
			request->cancelled.store(true, std::memory_order_release);
		}
	}

	void CookedMeshPageSource::Request(const uint32_t page, const uint64_t offsetBytes, const uint32_t sizeBytes)
	{
		auto request{ std::make_shared<TextureMipReader::Request>() };
		request->source = _pages;
		request->rangeOffset = offsetBytes;
		request->rangeSize = sizeBytes;
		_requests[page] = request;
		_reader->Enqueue(std::move(request));
	}

	IMeshPageSource::Poll CookedMeshPageSource::TryTake(const uint32_t page, std::vector<std::byte>& out)
	{
		const auto it{ _requests.find(page) };
		if (it == _requests.end())
		{
			return Poll::Failed; // 要求していない(ストリーマの約束違反。失敗として扱い、以後は読まない)
		}
		if (!it->second->done.load(std::memory_order_acquire))
		{
			return Poll::Pending;
		}
		const bool failed{ it->second->failed };
		if (failed)
		{
			ZEN_LOG(LogMeshPageSource, Warning, u8"メッシュのページ {Page} を読めませんでした: {Label}", page, _label.c_str());
		}
		else
		{
			out = std::move(it->second->bytes);
		}
		_requests.erase(it);
		return failed ? Poll::Failed : Poll::Ready;
	}

	void CookedMeshPageSource::Cancel(const uint32_t page)
	{
		const auto it{ _requests.find(page) };
		if (it != _requests.end())
		{
			it->second->cancelled.store(true, std::memory_order_release);
			_requests.erase(it);
		}
	}
}
