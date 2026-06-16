#include <ZnAsset/AsyncAssetLoader.h>

#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace zen
{
	struct AsyncReadHandle::State final
	{
		void Complete(AsyncReadResult&& inResult)
		{
			std::coroutine_handle<> continuation{};
			{
				std::lock_guard lock{ mutex };
				result = std::move(inResult);
				complete = true;
				continuation = awaitingCoroutine;
				awaitingCoroutine = {};
			}

			condition.notify_all();
			if (continuation)
			{
				continuation.resume();
			}
		}

		mutable std::mutex mutex{};
		mutable std::condition_variable condition{};
		AsyncReadResult result{};
		std::coroutine_handle<> awaitingCoroutine{};
		bool complete{};
	};

	namespace
	{
		[[nodiscard]] String MakeDefaultDebugName(const AssetStreamChunkRequest& request)
		{
			if (!request.debugName.IsEmpty())
			{
				return request.debugName;
			}
			return request.path;
		}

		[[nodiscard]] AsyncReadResult MakeFailure(AssetStreamChunkRequest request, StringView error)
		{
			AsyncReadResult result{};
			result.success = false;
			result.request = std::move(request);
			result.error = String{ error };
			return result;
		}

		[[nodiscard]] AsyncReadResult ReadChunk(IFileProvider& files, AssetStreamChunkRequest request)
		{
			if (request.path.IsEmpty())
			{
				return MakeFailure(std::move(request), u8"Async read path is empty.");
			}

			std::unique_ptr<IFileHandle> file{ files.OpenRead(request.path) };
			if (!file)
			{
				return MakeFailure(std::move(request), u8"Failed to open file for async read.");
			}

			const int64_t signedFileSize{ file->Size() };
			if (signedFileSize < 0)
			{
				return MakeFailure(std::move(request), u8"Failed to query file size for async read.");
			}

			const uint64_t fileSize{ static_cast<uint64_t>(signedFileSize) };
			if (request.offset > fileSize)
			{
				return MakeFailure(std::move(request), u8"Async read offset is past the end of the file.");
			}

			const uint64_t availableSize{ fileSize - request.offset };
			const uint64_t bytesToRead{ request.size == kReadToEnd ? availableSize : request.size };
			if (bytesToRead > availableSize)
			{
				return MakeFailure(std::move(request), u8"Async read range is past the end of the file.");
			}
			if (bytesToRead > static_cast<uint64_t>((std::numeric_limits<size_t>::max)()))
			{
				return MakeFailure(std::move(request), u8"Async read range is too large for this platform.");
			}

			if (!file->Seek(static_cast<int64_t>(request.offset)))
			{
				return MakeFailure(std::move(request), u8"Failed to seek before async read.");
			}

			std::vector<std::byte> data(static_cast<size_t>(bytesToRead));
			if (!data.empty() && !file->ReadExactly(std::span<std::byte>{ data.data(), data.size() }))
			{
				return MakeFailure(std::move(request), u8"Failed to read requested async range.");
			}

			AsyncReadResult result{};
			result.success = true;
			result.request = std::move(request);
			result.data = std::move(data);
			return result;
		}
	}

	AsyncReadHandle::AsyncReadHandle(std::shared_ptr<State> state) noexcept
		: _state{ std::move(state) }
	{
	}

	bool AsyncReadHandle::IsValid() const noexcept
	{
		return _state != nullptr;
	}

	bool AsyncReadHandle::IsComplete() const noexcept
	{
		if (!_state)
		{
			return true;
		}

		std::lock_guard lock{ _state->mutex };
		return _state->complete;
	}

	void AsyncReadHandle::Wait() const
	{
		if (!_state)
		{
			return;
		}

		std::unique_lock lock{ _state->mutex };
		_state->condition.wait(lock, [this]
			{
				return _state->complete;
			});
	}

	const AsyncReadResult& AsyncReadHandle::GetResult() const
	{
		Wait();
		return _state->result;
	}

	bool AsyncReadHandle::Awaiter::await_ready() const noexcept
	{
		return !handle || handle->IsComplete();
	}

	bool AsyncReadHandle::Awaiter::await_suspend(std::coroutine_handle<> continuation) noexcept
	{
		if (!handle || !handle->_state)
		{
			return false;
		}

		std::lock_guard lock{ handle->_state->mutex };
		if (handle->_state->complete)
		{
			return false;
		}

		handle->_state->awaitingCoroutine = continuation;
		return true;
	}

	AsyncReadResult AsyncReadHandle::Awaiter::await_resume()
	{
		if (!handle || !handle->_state)
		{
			return {};
		}

		handle->Wait();
		return std::move(handle->_state->result);
	}

	AsyncReadHandle::Awaiter AsyncReadHandle::operator co_await() noexcept
	{
		return Awaiter{ .handle = this };
	}

	SystemAsyncStorageBackend::SystemAsyncStorageBackend(IFileProvider& files, TaskSystem& tasks) noexcept
		: _files{ &files }
		, _tasks{ &tasks }
	{
	}

	AsyncStorageBackendKind SystemAsyncStorageBackend::GetKind() const noexcept
	{
		return AsyncStorageBackendKind::SystemFile;
	}

	DirectStorageCapabilities SystemAsyncStorageBackend::GetDirectStorageCapabilities() const
	{
		return QueryDirectStorageCapabilities();
	}

	AsyncReadHandle SystemAsyncStorageBackend::Read(const AssetStreamChunkRequest& request)
	{
		std::shared_ptr<AsyncReadHandle::State> state{ std::make_shared<AsyncReadHandle::State>() };
		AsyncReadHandle handle{ state };

		AssetStreamChunkRequest requestCopy{ request };
		const String debugName{ MakeDefaultDebugName(requestCopy) };
		[[maybe_unused]] TaskHandle taskHandle{ _tasks->Launch(debugName, [files = _files, request = std::move(requestCopy), state = std::move(state)]() mutable
			{
				state->Complete(ReadChunk(*files, std::move(request)));
			}) };

		return handle;
	}

	AsyncAssetLoader::AsyncAssetLoader(AsyncAssetLoaderDesc desc)
	{
		if (desc.backend)
		{
			_backend = std::move(desc.backend);
			return;
		}

		IFileProvider* files{ desc.files ? desc.files : &IFileProvider::GetPhysicalProvider() };
		_backend = CreateDefaultAsyncStorageBackend(*files, *desc.tasks);
	}

	AsyncAssetLoader::~AsyncAssetLoader() = default;

	AsyncStorageBackendKind AsyncAssetLoader::GetBackendKind() const noexcept
	{
		return _backend ? _backend->GetKind() : AsyncStorageBackendKind::SystemFile;
	}

	DirectStorageCapabilities AsyncAssetLoader::GetDirectStorageCapabilities() const
	{
		return _backend ? _backend->GetDirectStorageCapabilities() : QueryDirectStorageCapabilities();
	}

	AsyncReadHandle AsyncAssetLoader::LoadFileAsync(PathView path, AssetStreamPriority priority, StringView debugName)
	{
		AssetStreamChunkRequest request{};
		request.path = Path{ path };
		request.size = kReadToEnd;
		request.priority = priority;
		request.debugName = String{ debugName };
		return LoadChunkAsync(request);
	}

	AsyncReadHandle AsyncAssetLoader::LoadChunkAsync(const AssetStreamChunkRequest& request)
	{
		return _backend->Read(request);
	}

	std::unique_ptr<IAsyncStorageBackend> CreateDefaultAsyncStorageBackend(IFileProvider& files, TaskSystem& tasks)
	{
		return std::make_unique<SystemAsyncStorageBackend>(files, tasks);
	}
}
