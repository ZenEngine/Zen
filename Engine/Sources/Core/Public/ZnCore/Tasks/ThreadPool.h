#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <memory>

namespace zen
{
	using ThreadPoolFunction = InplaceFunction<void(), 128>;

	enum class TaskPriority : uint8_t
	{
		High,
		Normal,
		BackgroundHigh,
		BackgroundNormal,
		BackgroundLow,
		Count,
	};

	struct ThreadPoolDesc final
	{
		uint32_t workerCount{ 0 };
		StringView debugName{ u8"ThreadPool" };
		bool pinWorkersToCores{ false };
	};

	struct ThreadPoolWorkDesc final
	{
		StringView name{ u8"WorkItem" };
		TaskPriority priority{ TaskPriority::Normal };
	};

	class ZNCORE_API ThreadPool final
	{
	public:
		explicit ThreadPool(const ThreadPoolDesc& desc = {});
		~ThreadPool();

		ThreadPool(const ThreadPool&) = delete;
		ThreadPool& operator=(const ThreadPool&) = delete;

		void Enqueue(StringView name, ThreadPoolFunction function);
		void Enqueue(const ThreadPoolWorkDesc& desc, ThreadPoolFunction function);
		void Shutdown();

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept;
		[[nodiscard]] bool IsShutdownRequested() const noexcept;

		[[nodiscard]] static bool IsWorkerThread() noexcept;
		[[nodiscard]] static uint32_t GetCurrentWorkerIndex() noexcept;
		[[nodiscard]] static bool TryRunCurrentThreadWork();
		[[nodiscard]] static uint32_t GetRecommendedWorkerCount() noexcept;

	private:
		class Impl;

		std::unique_ptr<Impl> _impl;
	};
}
