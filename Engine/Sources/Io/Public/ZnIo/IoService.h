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

	struct IoServiceDesc final
	{
		IoBackendPreference backendPreference{ IoBackendPreference::Auto };
		ThreadPool* ioWorkerPool{ nullptr };
		IFileProvider* fileProvider{ nullptr };
	};

	class ZNIO_API IoService final
	{
	public:
		explicit IoService(const IoServiceDesc& desc = {});
		~IoService();

		IoService(const IoService&) = delete;
		IoService& operator=(const IoService&) = delete;

		[[nodiscard]] IoRequestHandle Read(const IoRequest& request);
		[[nodiscard]] const IoCapabilities& GetCapabilities() const noexcept;

	private:
		std::unique_ptr<WorkerThreadFileIoBackend> _backend{};
	};
}
