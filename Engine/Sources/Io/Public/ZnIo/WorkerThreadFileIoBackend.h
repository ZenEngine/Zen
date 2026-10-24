#pragma once

#include <ZnIo/IoApi.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/IoTypes.h>

#include <memory>

namespace zen
{
	class IFileProvider;
	class ThreadPool;
	struct IoRequestState;

	struct WorkerThreadFileIoBackendDesc final
	{
		ThreadPool* workerPool{ nullptr };
		IFileProvider* fileProvider{ nullptr };
	};

	class ZNIO_API WorkerThreadFileIoBackend final
	{
	public:
		explicit WorkerThreadFileIoBackend(const WorkerThreadFileIoBackendDesc& desc = {});
		~WorkerThreadFileIoBackend();

		WorkerThreadFileIoBackend(const WorkerThreadFileIoBackend&) = delete;
		WorkerThreadFileIoBackend& operator=(const WorkerThreadFileIoBackend&) = delete;

		[[nodiscard]] IoRequestHandle Read(const IoRequest& request);
		[[nodiscard]] const IoCapabilities& GetCapabilities() const noexcept;

	private:
		[[nodiscard]] static IoRequestHandle MakeCompletedHandle(IoResultCode code);
		static bool ValidateRequest(const IoRequest& request, IoResultCode& outCode) noexcept;
		static void ExecuteRead(IFileProvider& fileProvider, const std::shared_ptr<IoRequestState>& state);

		IFileProvider* _fileProvider{ nullptr };
		ThreadPool* _workers{ nullptr };
		IoCapabilities _capabilities{};
	};
}
