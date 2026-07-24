#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/DirectStorageCapabilities.h>
#include <ZnIo/IoTypes.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnCore/Misc/Path.h>
#include <ZnAsset/AsyncAssetLoader.h>
#include <ZnCore/Containers/Span.h>

#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnIo/IoService.h>

#include <algorithm>
#include <condition_variable>
#include <coroutine>
#include <cstdint>
#include <memory>
#include <limits>
#include <cstddef>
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
		[[nodiscard]] AsyncReadResult MakeFailure(AssetStreamChunkRequest request, StringView error)
		{
			AsyncReadResult result{};
			result.success = false;
			result.request = std::move(request);
			result.error = String{ error };
			return result;
		}

		[[nodiscard]] DirectStorageCapabilities ToDirectStorageCapabilities(const IoCapabilities& capabilities)
		{
			DirectStorageCapabilities result{};
			result.backendCompiledIn = capabilities.supportsDirectStorage;
			result.runtimeAvailable = capabilities.supportsDirectStorage;
			result.factoryAvailable = capabilities.supportsDirectStorage;
			result.gpuDecompressionAvailable = capabilities.supportsGpuDecompression;
			result.status = capabilities.supportsDirectStorage
				? DirectStorageSupportStatus::Available
				: DirectStorageSupportStatus::Unavailable;
			result.reason = capabilities.supportsDirectStorage
				? String{ u8"DirectStorage backend is available through IoService." }
				: String{ u8"IoService is using the worker-thread FileSystem backend." };
			return result;
		}

		[[nodiscard]] bool ResolveReadSize(
			IFileProvider& files,
			const AssetStreamChunkRequest& request,
			uint64_t& outBytesToRead,
			String& outError)
		{
			if (request.path.IsEmpty())
			{
				outError = u8"Async read path is empty.";
				return false;
			}

			std::unique_ptr<IFileHandle> file{ files.OpenRead(request.path) };
			if (!file)
			{
				outError = u8"Failed to open file for async read.";
				return false;
			}

			const int64_t signedFileSize{ file->Size() };
			if (signedFileSize < 0)
			{
				outError = u8"Failed to query file size for async read.";
				return false;
			}

			const uint64_t fileSize{ static_cast<uint64_t>(signedFileSize) };
			if (request.offset > fileSize)
			{
				outError = u8"Async read offset is past the end of the file.";
				return false;
			}

			const uint64_t availableSize{ fileSize - request.offset };
			const uint64_t bytesToRead{ request.size == kReadToEnd ? availableSize : request.size };
			if (bytesToRead > availableSize)
			{
				outError = u8"Async read range is past the end of the file.";
				return false;
			}
			if (bytesToRead > static_cast<uint64_t>((std::numeric_limits<size_t>::max)()))
			{
				outError = u8"Async read range is too large for this platform.";
				return false;
			}

			outBytesToRead = bytesToRead;
			return true;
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

	SystemAsyncStorageBackend::SystemAsyncStorageBackend(IoService& io, IFileProvider& files) noexcept
		: _io{ &io }
		, _files{ &files }
	{
	}

	AsyncStorageBackendKind SystemAsyncStorageBackend::GetKind() const noexcept
	{
		return AsyncStorageBackendKind::SystemFile;
	}

	DirectStorageCapabilities SystemAsyncStorageBackend::GetDirectStorageCapabilities() const
	{
		return ToDirectStorageCapabilities(_io->GetCapabilities());
	}

	AsyncReadHandle SystemAsyncStorageBackend::Read(const AssetStreamChunkRequest& request)
	{
		std::shared_ptr<AsyncReadHandle::State> state{ std::make_shared<AsyncReadHandle::State>() };
		AsyncReadHandle handle{ state };

		AssetStreamChunkRequest requestCopy{ request };
		uint64_t bytesToRead{};
		String error{};
		if (!ResolveReadSize(*_files, requestCopy, bytesToRead, error))
		{
			state->Complete(MakeFailure(std::move(requestCopy), error));
			return handle;
		}

		std::shared_ptr<AsyncReadResult> pendingResult{ std::make_shared<AsyncReadResult>() };
		pendingResult->request = requestCopy;
		pendingResult->data.resize(static_cast<size_t>(bytesToRead));
		if (bytesToRead == 0)
		{
			pendingResult->success = true;
			state->Complete(std::move(*pendingResult));
			return handle;
		}

		const IoRequestHandle ioHandle{ _io->Read(IoRequest{
			.source = IoSource{
				.path = requestCopy.path,
				.offset = requestCopy.offset,
				.sizeInBytes = bytesToRead },
			.destination = IoDestination{
				.cpuAddress = pendingResult->data.data(),
				.sizeInBytes = pendingResult->data.size() } }) };
		ioHandle.OnCompleted([state, pendingResult, bytesToRead](const IoResult& ioResult) mutable
			{
				if (!ioResult.Succeeded())
				{
					state->Complete(MakeFailure(std::move(pendingResult->request), u8"Failed to read requested async range through IoService."));
					return;
				}
				if (ioResult.bytesRead != bytesToRead)
				{
					state->Complete(MakeFailure(std::move(pendingResult->request), u8"IoService completed with an unexpected byte count."));
					return;
				}

				pendingResult->success = true;
				state->Complete(std::move(*pendingResult));
			});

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
		if (desc.io)
		{
			_backend = CreateDefaultAsyncStorageBackend(*desc.io, *files);
		}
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
		if (!_backend)
		{
			std::shared_ptr<AsyncReadHandle::State> state{ std::make_shared<AsyncReadHandle::State>() };
			state->Complete(MakeFailure(request, u8"AsyncAssetLoader requires an IoService or custom backend."));
			return AsyncReadHandle{ std::move(state) };
		}
		return _backend->Read(request);
	}

	std::unique_ptr<IAsyncStorageBackend> CreateDefaultAsyncStorageBackend(IoService& io, IFileProvider& files)
	{
		return std::make_unique<SystemAsyncStorageBackend>(io, files);
	}
}
