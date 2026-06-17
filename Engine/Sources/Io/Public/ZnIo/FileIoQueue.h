#pragma once

#include <ZnIo/IoApi.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/IoTypes.h>

#include <memory>

namespace zen
{
	class IFileProvider;
	class ThreadPool;
	class WorkerThreadFileIoBackend;

	struct FileIoQueueDesc final
	{
		ThreadPool* workerPool{ nullptr };
		IFileProvider* fileProvider{ nullptr };
	};

	class ZNIO_API FileIoQueue final
	{
	public:
		explicit FileIoQueue(const FileIoQueueDesc& desc = {});
		~FileIoQueue();

		FileIoQueue(const FileIoQueue&) = delete;
		FileIoQueue& operator=(const FileIoQueue&) = delete;

		[[nodiscard]] IoRequestHandle Read(const IoRequest& request);
		[[nodiscard]] const IoCapabilities& GetCapabilities() const noexcept;

	private:
		std::unique_ptr<WorkerThreadFileIoBackend> _backend{};
	};
}
