#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <memory>

namespace zen
{
	using ThreadPoolFunction = InplaceFunction<void(), 128>;

	struct ThreadPoolDesc final
	{
		uint32_t workerCount{ 0 };
		StringView debugName{ u8"ThreadPool" };
	};

	class ZNCORE_API ThreadPool final
	{
	public:
		explicit ThreadPool(const ThreadPoolDesc& desc = {});
		~ThreadPool();

		ThreadPool(const ThreadPool&) = delete;
		ThreadPool& operator=(const ThreadPool&) = delete;

		void Enqueue(StringView name, ThreadPoolFunction function);
		void Shutdown();

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept;
		[[nodiscard]] bool IsShutdownRequested() const noexcept;

		[[nodiscard]] static uint32_t GetRecommendedWorkerCount() noexcept;

	private:
		class Impl;

		std::unique_ptr<Impl> _impl;
	};
}
