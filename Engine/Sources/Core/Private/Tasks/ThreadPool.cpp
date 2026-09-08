#include <ZnCore/Windows/WindowsInstant.h>
#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Tasks/ThreadPool.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Strings/Format.h>

#include <concurrentqueue.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace zen
{
	namespace
	{
		thread_local bool GIsThreadPoolWorker{ false };
		thread_local uint32_t GThreadPoolWorkerIndex{ static_cast<uint32_t>(-1) };
		thread_local void* GThreadPoolWorkerPool{ nullptr };

		constexpr size_t PriorityCount{ static_cast<size_t>(TaskPriority::Count) };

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

	/**
	* ワーカープール本体。
	*
	* キューは優先度ごとに 1 本の moodycamel::ConcurrentQueue(ロックフリー MPMC)。
	* 以前の「ワーカー別 mutex+deque + try_lock スチール」は廃止した:
	* - ConcurrentQueue は生産者スレッドごとの内部サブキューを持ち、消費者は ConsumerToken で
	*   サブキューをローテーションするため、局所性とスチールに相当する負荷分散を内蔵している。
	* - 順序は「同一生産者内では FIFO、生産者間では不定」。プール用途ではスチールと同じ性質で問題ない。
	* - 優先度は High → BackgroundLow の順に try_dequeue するだけ(優先度間の厳密な公平性は保証しない)。
	*
	* スリープ/起床は従来どおり _pendingWork + condition_variable。Enqueue は _waitMutex を一瞬取ってから
	* notify する(述語評価と wait の隙間で通知が落ちる「lost wakeup」を防ぐ。非競合 mutex なのでコストは僅少)。
	*/
	class ThreadPool::Impl final
	{
	public:
		explicit Impl(const ThreadPoolDesc& desc)
			: _debugName{ desc.debugName.empty() ? StringView{ u8"ThreadPool" } : desc.debugName }
			, _pinWorkersToCores{ desc.pinWorkersToCores }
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

			ZEN_EXPECTS(!_shutdownRequested.load(std::memory_order::acquire));
			_pendingWork.fetch_add(1, std::memory_order::release);
			// 暗黙の生産者トークン(呼び出しスレッドごとの内部サブキュー)を使う。失敗はメモリ枯渇時のみ。
			[[maybe_unused]] const bool enqueued{ _queues[ToPriorityIndex(item.priority)].enqueue(std::move(item)) };
			ZEN_ASSERT(enqueued);

			// 述語評価(_pendingWork==0)と wait の間に割り込んでも通知が落ちないよう、mutex を経由してから起こす。
			{
				std::lock_guard lock{ _waitMutex };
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
			{
				std::lock_guard lock{ _waitMutex };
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
			// タスク内からの再入(待機中の手伝い)。ワーカーループの ConsumerToken はここからは使えないので
			// トークン無しで取り出す(正しく動くが、ローテーション状態を持たない分わずかに遅い)。
			return TryRunOne(nullptr);
		}

	private:
		using WorkQueue = moodycamel::ConcurrentQueue<WorkItem>;
		/** ワーカースレッドが優先度ごとに持つ消費者トークン(ConcurrentQueue の消費者側ローテーション状態)。 */
		using ConsumerTokens = std::vector<moodycamel::ConsumerToken>;

		[[nodiscard]] bool TryPopAny(ConsumerTokens* tokens, WorkItem& outWork)
		{
			// High → BackgroundLow の順で探す。
			for (size_t priorityIndex{ 0 }; priorityIndex < PriorityCount; ++priorityIndex)
			{
				WorkQueue& queue{ _queues[priorityIndex] };
				const bool dequeued{ tokens != nullptr
					? queue.try_dequeue((*tokens)[priorityIndex], outWork)
					: queue.try_dequeue(outWork) };
				if (dequeued)
				{
					_pendingWork.fetch_sub(1, std::memory_order::acq_rel);
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] bool TryRunOne(ConsumerTokens* tokens)
		{
			WorkItem work{};
			if (!TryPopAny(tokens, work))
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

			ConsumerTokens tokens{};
			tokens.reserve(PriorityCount);
			for (WorkQueue& queue : _queues)
			{
				tokens.emplace_back(queue);
			}

			for (;;)
			{
				if (TryRunOne(&tokens))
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
		// ConcurrentQueue の既定コンストラクタは explicit(容量引数付き)なので {} でのリスト初期化はできない(既定初期化する)。
		std::array<WorkQueue, PriorityCount> _queues;
		std::vector<std::jthread> _workers{};
		std::mutex _waitMutex{};
		std::condition_variable_any _condition{};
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
