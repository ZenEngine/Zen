#include <ZnIo/IoTypes.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/FileIoQueue.h>
#include <ZnIo/WorkerThreadFileIoBackend.h>

#include <ZnCore/Tasks/ThreadPool.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <ZnCore/Containers/Span.h>
#include <utility>

namespace zen
{
	struct IoRequestState final
	{
		explicit IoRequestState(IoRequest inRequest)
			: request{ std::move(inRequest) }
		{
		}

		IoRequest request{};
		mutable std::mutex mutex{};
		mutable std::condition_variable condition{};
		std::atomic<IoRequestStatus> status{ IoRequestStatus::Pending };
		IoResult result{};
		IoCompletionCallback completionCallback{};
	};

	namespace
	{
		void CompleteRequest(
			const std::shared_ptr<IoRequestState>& state,
			const IoRequestStatus status,
			const IoResult result)
		{
			IoCompletionCallback callback{};
			{
				std::lock_guard lock{ state->mutex };
				state->result = result;
				state->status.store(status, std::memory_order::release);
				callback = std::move(state->completionCallback);
			}
			state->condition.notify_all();
			if (callback)
			{
				callback(result);
			}
		}
	}

	IoRequestHandle::IoRequestHandle(std::shared_ptr<IoRequestState> state)
		: _state{ std::move(state) }
	{
	}

	bool IoRequestHandle::IsValid() const noexcept
	{
		return static_cast<bool>(_state);
	}

	IoRequestStatus IoRequestHandle::GetStatus() const noexcept
	{
		return _state ? _state->status.load(std::memory_order::acquire) : IoRequestStatus::Failed;
	}

	IoResult IoRequestHandle::GetResult() const noexcept
	{
		if (!_state)
		{
			return IoResult{ .code = IoResultCode::InvalidRequest };
		}
		std::lock_guard lock{ _state->mutex };
		return _state->result;
	}

	bool IoRequestHandle::IsComplete() const noexcept
	{
		const IoRequestStatus status{ GetStatus() };
		return status == IoRequestStatus::Completed
			|| status == IoRequestStatus::Failed
			|| status == IoRequestStatus::Cancelled;
	}

	void IoRequestHandle::Wait() const
	{
		if (!_state)
		{
			return;
		}

		std::unique_lock lock{ _state->mutex };
		_state->condition.wait(lock, [this]
			{
				return IsComplete();
			});
	}

	void IoRequestHandle::OnCompleted(IoCompletionCallback callback) const
	{
		if (!_state)
		{
			callback(IoResult{ .code = IoResultCode::InvalidRequest });
			return;
		}

		IoResult completedResult{};
		{
			std::lock_guard lock{ _state->mutex };
			if (!IsComplete())
			{
				_state->completionCallback = std::move(callback);
				return;
			}
			completedResult = _state->result;
		}

		callback(completedResult);
	}

	WorkerThreadFileIoBackend::WorkerThreadFileIoBackend(const WorkerThreadFileIoBackendDesc& desc)
		: _fileProvider{ desc.fileProvider ? desc.fileProvider : &IFileProvider::GetPhysicalProvider() }
		, _workers{ desc.workerPool }
	{
		_capabilities.maxInFlightRequests = _workers ? _workers->GetWorkerCount() : 0;
	}

	WorkerThreadFileIoBackend::~WorkerThreadFileIoBackend() = default;

	IoRequestHandle WorkerThreadFileIoBackend::Read(const IoRequest& request)
	{
		if (!_workers)
		{
			return MakeCompletedHandle(IoResultCode::InvalidRequest);
		}

		IoResultCode validationCode{ IoResultCode::Success };
		if (!ValidateRequest(request, validationCode))
		{
			return MakeCompletedHandle(validationCode);
		}

		std::shared_ptr<IoRequestState> state{ std::make_shared<IoRequestState>(request) };
		IFileProvider* fileProvider{ _fileProvider };
		_workers->Enqueue(u8"IoRead", [state, fileProvider]
			{
				ExecuteRead(*fileProvider, state);
			});
		return IoRequestHandle{ std::move(state) };
	}

	const IoCapabilities& WorkerThreadFileIoBackend::GetCapabilities() const noexcept
	{
		return _capabilities;
	}

	IoRequestHandle WorkerThreadFileIoBackend::MakeCompletedHandle(const IoResultCode code)
	{
		std::shared_ptr<IoRequestState> state{ std::make_shared<IoRequestState>(IoRequest{}) };
		const IoRequestStatus status{ code == IoResultCode::Success ? IoRequestStatus::Completed : IoRequestStatus::Failed };
		CompleteRequest(state, status, IoResult{ .code = code });
		return IoRequestHandle{ std::move(state) };
	}

	bool WorkerThreadFileIoBackend::ValidateRequest(const IoRequest& request, IoResultCode& outCode) noexcept
	{
		if (request.destination.type != IoDestinationType::CpuMemory)
		{
			outCode = IoResultCode::InvalidRequest;
			return false;
		}
		if (request.source.path.IsEmpty())
		{
			outCode = IoResultCode::InvalidRequest;
			return false;
		}
		if (request.source.sizeInBytes > request.destination.sizeInBytes)
		{
			outCode = IoResultCode::InvalidRequest;
			return false;
		}
		if (request.source.offset > static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()))
		{
			outCode = IoResultCode::InvalidRequest;
			return false;
		}
		if (request.source.sizeInBytes > static_cast<uint64_t>((std::numeric_limits<size_t>::max)()))
		{
			outCode = IoResultCode::InvalidRequest;
			return false;
		}
		if (request.source.sizeInBytes > 0 && request.destination.cpuAddress == nullptr)
		{
			outCode = IoResultCode::InvalidRequest;
			return false;
		}

		outCode = IoResultCode::Success;
		return true;
	}

	void WorkerThreadFileIoBackend::ExecuteRead(IFileProvider& fileProvider, const std::shared_ptr<IoRequestState>& state)
	{
		state->status.store(IoRequestStatus::Running, std::memory_order::release);

		std::unique_ptr<IFileHandle> file{ fileProvider.OpenRead(state->request.source.path) };
		if (!file)
		{
			CompleteRequest(state, IoRequestStatus::Failed, IoResult{ .code = IoResultCode::FileOpenFailed });
			return;
		}

		if (!file->Seek(static_cast<int64_t>(state->request.source.offset)))
		{
			CompleteRequest(state, IoRequestStatus::Failed, IoResult{ .code = IoResultCode::SeekFailed });
			return;
		}

		zen::Span<std::byte> destination{
			static_cast<std::byte*>(state->request.destination.cpuAddress),
			static_cast<size_t>(state->request.source.sizeInBytes) };
		if (!file->ReadExactly(destination))
		{
			CompleteRequest(state, IoRequestStatus::Failed, IoResult{ .code = IoResultCode::ReadFailed });
			return;
		}

		CompleteRequest(
			state,
			IoRequestStatus::Completed,
			IoResult{
				.code = IoResultCode::Success,
				.bytesRead = state->request.source.sizeInBytes });
	}

	FileIoQueue::FileIoQueue(const FileIoQueueDesc& desc)
		: _backend{ std::make_unique<WorkerThreadFileIoBackend>(WorkerThreadFileIoBackendDesc{
			.workerPool = desc.workerPool,
			.fileProvider = desc.fileProvider }) }
	{
	}

	FileIoQueue::~FileIoQueue() = default;

	IoRequestHandle FileIoQueue::Read(const IoRequest& request)
	{
		return _backend->Read(request);
	}

	const IoCapabilities& FileIoQueue::GetCapabilities() const noexcept
	{
		return _backend->GetCapabilities();
	}
}
