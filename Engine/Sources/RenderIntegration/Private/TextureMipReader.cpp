#include "TextureMipReader.h"
#include <ZnCore/Logging/Log.h>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTextureMipReader, Info, All);

	TextureMipReader::TextureMipReader()
	{
		_thread = std::thread([this]
			{
				for (;;)
				{
					std::shared_ptr<Request> request{};
					{
						std::unique_lock lock{ _mutex };
						_cv.wait(lock, [this] { return _stop || !_queue.empty(); });
						if (_stop)
						{
							return;
						}
						request = std::move(_queue.front());
						_queue.pop_front();
					}
					if (request->cancelled.load(std::memory_order_acquire))
					{
						request->failed = true;
					}
					else if (request->rangeSize != 0)
					{
						request->failed = !request->source
							|| !request->source->ReadRange(request->rangeOffset, request->rangeSize, request->bytes);
					}
					else
					{
						request->failed = !request->source || !request->source->Read(request->bytes) || request->bytes.empty();
					}
					request->done.store(true, std::memory_order_release);
				}
			});
	}

	TextureMipReader::~TextureMipReader()
	{
		{
			const std::scoped_lock lock{ _mutex };
			_stop = true;
		}
		_cv.notify_one();
		if (_thread.joinable())
		{
			_thread.join();
		}
	}

	void TextureMipReader::Enqueue(std::shared_ptr<Request> request)
	{
		{
			const std::scoped_lock lock{ _mutex };
			_queue.push_back(std::move(request));
		}
		_cv.notify_one();
	}

	CookedTextureMipSource::CookedTextureMipSource(std::shared_ptr<TextureMipReader> reader,
		std::vector<std::shared_ptr<AssetChunkSource>> mipSources, std::u8string label)
		: _reader{ std::move(reader) }
		, _mipSources{ std::move(mipSources) }
		, _label{ std::move(label) }
		, _requests(_mipSources.size())
		, _failed(_mipSources.size(), false)
	{
	}

	MipAcquireResult CookedTextureMipSource::TryAcquireMip(const uint32_t mip, Span<const std::byte>& outData)
	{
		if (mip >= _mipSources.size() || _failed[mip])
		{
			return MipAcquireResult::Failed;
		}
		std::shared_ptr<TextureMipReader::Request>& request{ _requests[mip] };
		if (!request)
		{
			request = std::make_shared<TextureMipReader::Request>();
			request->source = _mipSources[mip];
			_reader->Enqueue(request);
			return MipAcquireResult::Pending;
		}
		if (!request->done.load(std::memory_order_acquire))
		{
			return MipAcquireResult::Pending;
		}
		if (request->failed)
		{
			ZEN_LOG(LogTextureMipReader, Warning, u8"テクスチャの mip {Mip} を読めませんでした(以後この mip は読み込まない): {Path}",
				mip, _label.c_str());
			_failed[mip] = true;
			request.reset();
			return MipAcquireResult::Failed;
		}
		outData = Span<const std::byte>{ request->bytes.data(), request->bytes.size() };
		return MipAcquireResult::Ready;
	}

	void CookedTextureMipSource::ReleaseMip(const uint32_t mip)
	{
		if (mip < _requests.size())
		{
			_requests[mip].reset();
		}
	}
}
