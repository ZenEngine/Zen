#include <ZnCore/Tasks/ThreadPool.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Strings/Format.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace zen
{
	class ThreadPool::Impl final
	{
	public:
		explicit Impl(const ThreadPoolDesc& desc)
			: _debugName{ desc.debugName.empty() ? StringView{ u8"ThreadPool" } : desc.debugName }
		{
			const uint32_t workerCount{ desc.workerCount != 0 ? desc.workerCount : GetRecommendedWorkerCount() };
			_workers.reserve(workerCount);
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
			ZEN_EXPECTS(function != nullptr);

			WorkItem item
			{
				.name = name.empty() ? String{ u8"WorkItem" } : String{ name },
				.function = std::move(function)
			};

			{
				std::lock_guard lock{ _mutex };
				ZEN_EXPECTS(!_shutdownRequested);
				_workItems.emplace_back(std::move(item));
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

			{
				std::lock_guard lock{ _mutex };
				_shutdownRequested = true;
			}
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
			std::lock_guard lock{ _mutex };
			return _shutdownRequested;
		}

	private:
		struct WorkItem final
		{
			String name{ u8"WorkItem" };
			ThreadPoolFunction function{};
		};

		void WorkerMain(const uint32_t workerIndex, std::stop_token stopToken)
		{
			const String threadName{ Format(u8"{}.Worker{}", _debugName, workerIndex) };
			ZEN_PROFILE_THREAD_NAME(reinterpret_cast<const char*>(threadName.GetData()));

			for (;;)
			{
				WorkItem work{};
				{
					std::unique_lock lock{ _mutex };
					_condition.wait(lock, stopToken, [this]
						{
							return _shutdownRequested || !_workItems.empty();
						});

					if (_workItems.empty())
					{
						if (_shutdownRequested)
						{
							return;
						}
						continue;
					}

					work = std::move(_workItems.front());
					_workItems.pop_front();
				}

				ZEN_PROFILE_ZONE_NAMED("ThreadPool Work");
				ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(work.name.GetData()), work.name.Len());
				work.function();
			}
		}

		String _debugName{};
		std::vector<std::jthread> _workers{};
		mutable std::mutex _mutex{};
		std::condition_variable_any _condition{};
		std::deque<WorkItem> _workItems{};
		bool _shutdownRequested{ false };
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
