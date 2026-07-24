#include <ZnCore/Strings/String.h>
#include <ZnCore/Windows/WindowsInstant.h>
#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Tasks/ThreadPool.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Strings/Format.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		thread_local bool GIsThreadPoolWorker{ false };
		thread_local uint32_t GThreadPoolWorkerIndex{ static_cast<uint32_t>(-1) };
		thread_local void* GThreadPoolWorkerPool{ nullptr };

		[[nodiscard]] constexpr size_t ToPriorityIndex(const TaskPriority priority) noexcept
		{
			return static_cast<size_t>(priority);
		}

		struct WorkItem final
		{
			String name{ u8"WorkItem" };
			TaskPriority priority{ TaskPriority::Normal };
			ThreadPoolFunction function{};
			[[maybe_unused]] PlatformInstant enqueuedAt{};
		};

		class WorkerThreadScope final
		{
		public:
			WorkerThreadScope(void* pool, const uint32_t workerIndex) noexcept
				: _previousIsWorker{ GIsThreadPoolWorker }
				, _previousWorkerIndex{ GThreadPoolWorkerIndex }
				, _previousPool{ GThreadPoolWorkerPool }
			{
				GIsThreadPoolWorker = true;
				GThreadPoolWorkerIndex = workerIndex;
				GThreadPoolWorkerPool = pool;
			}

			~WorkerThreadScope()
			{
				GIsThreadPoolWorker = _previousIsWorker;
				GThreadPoolWorkerIndex = _previousWorkerIndex;
				GThreadPoolWorkerPool = _previousPool;
			}

			WorkerThreadScope(const WorkerThreadScope&) = delete;
			WorkerThreadScope& operator=(const WorkerThreadScope&) = delete;

		private:
			bool _previousIsWorker{};
			uint32_t _previousWorkerIndex{};
			void* _previousPool{};
		};
	}

	class ThreadPool::Impl final
	{
	public:
		explicit Impl(const ThreadPoolDesc& desc)
			: _debugName{ desc.debugName.empty() ? StringView{ u8"ThreadPool" } : desc.debugName }
			, _pinWorkersToCores{ desc.pinWorkersToCores }
		{
			const uint32_t workerCount{ desc.workerCount != 0 ? desc.workerCount : GetRecommendedWorkerCount() };
			_workerQueues.reserve(workerCount);
			_workers.reserve(workerCount);
			for (uint32_t workerIndex{ 0 }; workerIndex < workerCount; ++workerIndex)
			{
				_workerQueues.emplace_back(std::make_unique<WorkerQueue>());
			}
			for (uint32_t workerIndex{ 0 }; workerIndex < workerCount; ++workerIndex)
			{
				_workers.emplace_back([this, workerIndex](std::stop_token stopToken) { WorkerMain(workerIndex, stopToken); });
			}
		}

		~Impl()
		{
			Shutdown();
		}

		void Enqueue(const StringView name, ThreadPoolFunction function)
		{
			Enqueue(ThreadPoolWorkDesc{ .name = name }, std::move(function));
		}

		void Enqueue(const ThreadPoolWorkDesc& desc, ThreadPoolFunction function)
		{
			ZEN_EXPECTS(function != nullptr);

			WorkItem item
			{
				.name = desc.name.empty() ? String{ u8"WorkItem" } : String{ desc.name },
				.priority = desc.priority,
				.function = std::move(function)
			};
			if constexpr (ZEN_PROFILE_ACTIVE != 0)
			{
				item.enqueuedAt = PlatformInstant::Now();
			}

			const uint32_t targetWorker{ SelectTargetWorker() };
			ZEN_EXPECTS(!_shutdownRequested.load(std::memory_order::acquire));
			_pendingWork.fetch_add(1, std::memory_order::release);
			{
				std::lock_guard lock{ _workerQueues[targetWorker]->mutex };
				_workerQueues[targetWorker]->workItems[ToPriorityIndex(item.priority)].emplace_back(std::move(item));
			}

			_condition.notify_one();
		}

		void Shutdown()
		{
			bool expected{ false };
			if (!_shutdownStarted.compare_exchange_strong(expected, true, std::memory_order::acq_rel))
			{
				return;
			}

			_shutdownRequested.store(true, std::memory_order::release);
			for (std::jthread& worker : _workers)
			{
				worker.request_stop();
			}
			_condition.notify_all();

			for (std::jthread& worker : _workers)
			{
				if (worker.joinable())
				{
					worker.join();
				}
			}
		}

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept
		{
			return static_cast<uint32_t>(_workers.size());
		}

		[[nodiscard]] bool IsShutdownRequested() const noexcept
		{
			return _shutdownRequested.load(std::memory_order::acquire);
		}

		[[nodiscard]] bool TryRunCurrentThreadWork()
		{
			if (!GIsThreadPoolWorker || GThreadPoolWorkerPool != this)
			{
				return false;
			}
			return TryRunOne(GThreadPoolWorkerIndex);
		}

	private:
		struct WorkerQueue final
		{
			std::mutex mutex{};
			std::array<std::deque<WorkItem>, ToPriorityIndex(TaskPriority::Count)> workItems{};
		};

		[[nodiscard]] uint32_t SelectTargetWorker() noexcept
		{
			const uint32_t workerCount{ GetWorkerCount() };
			ZEN_ASSERT(workerCount > 0);
			if (GIsThreadPoolWorker && GThreadPoolWorkerPool == this && GThreadPoolWorkerIndex < workerCount)
			{
				return GThreadPoolWorkerIndex;
			}
			return _nextExternalWorker.fetch_add(1, std::memory_order::relaxed) % workerCount;
		}

		[[nodiscard]] static bool PopFromQueueLocked(WorkerQueue& queue, WorkItem& outWork)
		{
			for (std::deque<WorkItem>& priorityQueue : queue.workItems)
			{
				if (!priorityQueue.empty())
				{
					outWork = std::move(priorityQueue.front());
					priorityQueue.pop_front();
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] bool TryPopLocal(const uint32_t workerIndex, WorkItem& outWork)
		{
			WorkerQueue& queue{ *_workerQueues[workerIndex] };
			std::lock_guard lock{ queue.mutex };
			return PopFromQueueLocked(queue, outWork);
		}

		[[nodiscard]] bool TrySteal(const uint32_t workerIndex, WorkItem& outWork)
		{
			const uint32_t workerCount{ GetWorkerCount() };
			for (uint32_t offset{ 1 }; offset < workerCount; ++offset)
			{
				const uint32_t victimIndex{ (workerIndex + offset) % workerCount };
				WorkerQueue& victimQueue{ *_workerQueues[victimIndex] };
				std::unique_lock lock{ victimQueue.mutex, std::try_to_lock };
				if (!lock.owns_lock())
				{
					continue;
				}
				if (PopFromQueueLocked(victimQueue, outWork))
				{
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] bool TryPopAny(const uint32_t workerIndex, WorkItem& outWork)
		{
			if (TryPopLocal(workerIndex, outWork))
			{
				_pendingWork.fetch_sub(1, std::memory_order::acq_rel);
				return true;
			}
			if (TrySteal(workerIndex, outWork))
			{
				_pendingWork.fetch_sub(1, std::memory_order::acq_rel);
				return true;
			}
			return false;
		}

		[[nodiscard]] bool TryRunOne(const uint32_t workerIndex)
		{
			WorkItem work{};
			if (!TryPopAny(workerIndex, work))
			{
				return false;
			}

			Execute(work);
			return true;
		}

		static void Execute(WorkItem& work)
		{
			ZEN_PROFILE_ZONE_NAMED("ThreadPool Work");
			ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(work.name.GetData()), work.name.Len());
			if constexpr (ZEN_PROFILE_ACTIVE != 0)
			{
				const PlatformInstant startTime{ PlatformInstant::Now() };
				const int64_t queueWaitUs{ static_cast<int64_t>(startTime.DurationSince(work.enqueuedAt).AsNanoSeconds() / 1'000u) };
				ZEN_PROFILE_PLOT("ThreadPool Queue Wait us", queueWaitUs);
			}
			work.function();
		}

		void WorkerMain(const uint32_t workerIndex, std::stop_token stopToken)
		{
			const WorkerThreadScope workerThreadScope{ this, workerIndex };
			const String threadName{ Format(u8"{}.Worker{}", _debugName, workerIndex) };
			ZEN_PROFILE_THREAD_NAME(reinterpret_cast<const char*>(threadName.GetData()));
			if (_pinWorkersToCores)
			{
				[[maybe_unused]] const bool affinitySet{ PlatformMisc::SetCurrentThreadAffinity(workerIndex, GetWorkerCount()) };
			}

			for (;;)
			{
				if (TryRunOne(workerIndex))
				{
					continue;
				}

				std::unique_lock lock{ _waitMutex };
				_condition.wait(lock, stopToken, [this]
					{
						return _shutdownRequested.load(std::memory_order::acquire)
							|| _pendingWork.load(std::memory_order::acquire) != 0;
					});

				if (_pendingWork.load(std::memory_order::acquire) == 0
					&& _shutdownRequested.load(std::memory_order::acquire))
				{
					return;
				}
			}
		}

		String _debugName{};
		bool _pinWorkersToCores{};
		std::vector<std::unique_ptr<WorkerQueue>> _workerQueues{};
		std::vector<std::jthread> _workers{};
		std::mutex _waitMutex{};
		std::condition_variable_any _condition{};
		std::atomic<uint32_t> _nextExternalWorker{ 0 };
		std::atomic<uint32_t> _pendingWork{ 0 };
		std::atomic<bool> _shutdownRequested{ false };
		std::atomic<bool> _shutdownStarted{ false };
	};

	ThreadPool::ThreadPool(const ThreadPoolDesc& desc)
		: _impl{ std::make_unique<Impl>(desc) }
	{
	}

	ThreadPool::~ThreadPool() = default;

	void ThreadPool::Enqueue(const StringView name, ThreadPoolFunction function)
	{
		_impl->Enqueue(name, std::move(function));
	}

	void ThreadPool::Enqueue(const ThreadPoolWorkDesc& desc, ThreadPoolFunction function)
	{
		_impl->Enqueue(desc, std::move(function));
	}

	void ThreadPool::Shutdown()
	{
		_impl->Shutdown();
	}

	uint32_t ThreadPool::GetWorkerCount() const noexcept
	{
		return _impl->GetWorkerCount();
	}

	bool ThreadPool::IsShutdownRequested() const noexcept
	{
		return _impl->IsShutdownRequested();
	}

	bool ThreadPool::IsWorkerThread() noexcept
	{
		return GIsThreadPoolWorker;
	}

	uint32_t ThreadPool::GetCurrentWorkerIndex() noexcept
	{
		return GThreadPoolWorkerIndex;
	}

	bool ThreadPool::TryRunCurrentThreadWork()
	{
		if (!GIsThreadPoolWorker || GThreadPoolWorkerPool == nullptr)
		{
			return false;
		}
		return static_cast<Impl*>(GThreadPoolWorkerPool)->TryRunCurrentThreadWork();
	}

	uint32_t ThreadPool::GetRecommendedWorkerCount() noexcept
	{
		const uint32_t hardwareThreads{ std::thread::hardware_concurrency() };
		if (hardwareThreads <= 2)
		{
			return 1;
		}
		return hardwareThreads - 1;
	}
}
