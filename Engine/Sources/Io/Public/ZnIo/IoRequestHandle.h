#pragma once

#include <ZnIo/IoApi.h>
#include <ZnIo/IoTypes.h>

#include <ZnCore/Functional/InplaceFunction.h>

#include <memory>

namespace zen
{
	struct IoRequestState;
	class WorkerThreadFileIoBackend;
	using IoCompletionCallback = InplaceFunction<void(const IoResult&), 128>;

	class ZNIO_API IoRequestHandle final
	{
	public:
		IoRequestHandle() = default;

		[[nodiscard]] bool IsValid() const noexcept;
		[[nodiscard]] IoRequestStatus GetStatus() const noexcept;
		[[nodiscard]] IoResult GetResult() const noexcept;
		[[nodiscard]] bool IsComplete() const noexcept;
		void Wait() const;
		void OnCompleted(IoCompletionCallback callback) const;

	private:
		friend class WorkerThreadFileIoBackend;

		explicit IoRequestHandle(std::shared_ptr<IoRequestState> state);

		std::shared_ptr<IoRequestState> _state{};
	};
}
