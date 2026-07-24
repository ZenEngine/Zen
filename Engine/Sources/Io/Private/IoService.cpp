#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/IoTypes.h>
#include <ZnIo/IoService.h>
#include <ZnIo/WorkerThreadFileIoBackend.h>

#include <memory>

namespace zen
{
	IoService::IoService(const IoServiceDesc& desc)
	{
		// 現時点では DirectStorage backend は未実装なので、Auto/DirectStorage 指定でも
		// 安全な FileSystem worker backend にフォールバックする。
		_backend = std::make_unique<WorkerThreadFileIoBackend>(WorkerThreadFileIoBackendDesc{
			.workerPool = desc.ioWorkerPool,
			.fileProvider = desc.fileProvider });
	}

	IoService::~IoService() = default;

	IoRequestHandle IoService::Read(const IoRequest& request)
	{
		return _backend->Read(request);
	}

	const IoCapabilities& IoService::GetCapabilities() const noexcept
	{
		return _backend->GetCapabilities();
	}
}
