#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Windows/WindowsInstant.h>
#include <ZnCore/Tasks/TaskSystem.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Tasks/ThreadPool.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <initializer_list>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

namespace zen
{
	namespace
	{
		thread_local bool GIsPumpingNamedThread{ false };
		thread_local TaskExecutionTarget GPumpingNamedThreadTarget{ TaskExecutionTarget::Count };

		[[nodiscard]] constexpr size_t ToExecutionTargetIndex(const TaskExecutionTarget target) noexcept
		{
			return static_cast<size_t>(target);
		}

		[[nodiscard]] constexpr bool IsNamedExecutionTarget(const TaskExecutionTarget target) noexcept
		{
			return target != TaskExecutionTarget::Worker && target != TaskExecutionTarget::Count;
		}

		[[nodiscard]] constexpr size_t CStringLength(const char* text) noexcept
		{
			size_t length{ 0 };
			while (text[length] != '\0')
			{
				++length;
			}
			return length;
		}

		[[nodiscard]] constexpr const char* GetExecutionTargetProfilerName(const TaskExecutionTarget target) noexcept
		{
			switch (target)
			{
			case TaskExecutionTarget::Worker:
				return "Worker";
			case TaskExecutionTarget::GameThread:
				return "GameThread";
			case TaskExecutionTarget::RenderThread:
				return "RenderThread";
			case TaskExecutionTarget::RhiThread:
				return "RhiThread";
			default:
				return "Unknown";
			}
		}

		class NamedThreadPumpScope final
		{
		public:
			explicit NamedThreadPumpScope(const TaskExecutionTarget target) noexcept
				: _previousIsPumping{ GIsPumpingNamedThread }
				, _previousTarget{ GPumpingNamedThreadTarget }
			{
				GIsPumpingNamedThread = true;
				GPumpingNamedThreadTarget = target;
			}

			~NamedThreadPumpScope()
			{
				GIsPumpingNamedThread = _previousIsPumping;
				GPumpingNamedThreadTarget = _previousTarget;
			}

			NamedThreadPumpScope(const NamedThreadPumpScope&) = delete;
			NamedThreadPumpScope& operator=(const NamedThreadPumpScope&) = delete;

		private:
			bool _previousIsPumping{};
			TaskExecutionTarget _previousTarget{ TaskExecutionTarget::Count };
		};
	}

	struct TaskHandle::State final
	{
		explicit State(const TaskExecutionTarget inTarget = TaskExecutionTarget::Worker) noexcept
			: target{ inTarget }
		{
		}

		[[nodiscard]] bool MarkComplete()
		{
			return MarkTerminal(TaskStatus::Completed);
		}

		[[nodiscard]] bool MarkCancelled()
		{
			return MarkCancelledFromPending();
		}

		[[nodiscard]] bool MarkRunning()
		{
			TaskStatus expected{ TaskStatus::Pending };
			return status.compare_exchange_strong(expected, TaskStatus::Running, std::memory_order::acq_rel);
		}

		[[nodiscard]] bool IsComplete() const noexcept
		{
			const TaskStatus current{ status.load(std::memory_order::acquire) };
			return current == TaskStatus::Completed || current == TaskStatus::Cancelled;
		}

		[[nodiscard]] bool IsCancelled() const noexcept
		{
			return status.load(std::memory_order::acquire) == TaskStatus::Cancelled;
		}

		[[nodiscard]] TaskStatus GetStatus() const noexcept
		{
			return status.load(std::memory_order::acquire);
		}

		[[nodiscard]] bool MarkTerminal(const TaskStatus terminalStatus)
		{
			TArray<TaskCompletionCallback> callbacks{};
			{
				std::lock_guard lock{ mutex };
				const TaskStatus current{ status.load(std::memory_order::acquire) };
				if (current == TaskStatus::Completed || current == TaskStatus::Cancelled)
				{
					return false;
				}
				status.store(terminalStatus, std::memory_order::release);
				callbacks = std::move(completionCallbacks);
			}

			condition.notify_all();
			for (TaskCompletionCallback& callback : callbacks)
			{
				callback();
			}
			return true;
		}

		[[nodiscard]] bool MarkCancelledFromPending()
		{
			TArray<TaskCompletionCallback> callbacks{};
			{
				std::lock_guard lock{ mutex };
				TaskStatus expected{ TaskStatus::Pending };
				if (!status.compare_exchange_strong(expected, TaskStatus::Cancelled, std::memory_order::acq_rel))
				{
					return false;
				}
				callbacks = std::move(completionCallbacks);
			}

			condition.notify_all();
			for (TaskCompletionCallback& callback : callbacks)
			{
				callback();
			}
			return true;
		}

		void OnCompleted(TaskCompletionCallback callback)
		{
			bool runImmediately{ false };
			{
				std::lock_guard lock{ mutex };
				const TaskStatus current{ status.load(std::memory_order::acquire) };
				if (current == TaskStatus::Completed || current == TaskStatus::Cancelled)
				{
					runImmediately = true;
				}
				else
				{
					completionCallbacks.push_back(std::move(callback));
				}
			}

			if (runImmediately)
			{
				callback();
			}
		}

		std::atomic<TaskStatus> status{ TaskStatus::Pending };
		TaskExecutionTarget target{ TaskExecutionTarget::Worker };
		mutable std::mutex mutex{};
		mutable std::condition_variable condition{};
		TArray<TaskCompletionCallback> completionCallbacks{};
	};

	TaskHandle::TaskHandle(std::shared_ptr<State> state) noexcept
		: _state{ std::move(state) }
	{
	}

	bool TaskHandle::IsValid() const noexcept
	{
		return _state != nullptr;
	}

	bool TaskHandle::IsComplete() const noexcept
	{
		return !_state || _state->IsComplete();
	}

	bool TaskHandle::IsCancelled() const noexcept
	{
		return _state && _state->IsCancelled();
	}

	TaskStatus TaskHandle::GetStatus() const noexcept
	{
		return _state ? _state->GetStatus() : TaskStatus::Completed;
	}

	bool TaskHandle::Cancel() const
	{
		return _state && _state->MarkCancelled();
	}

	void TaskHandle::OnCompleted(TaskCompletionCallback callback) const
	{
		if (!_state)
		{
			callback();
			return;
		}

		_state->OnCompleted(std::move(callback));
	}

	void TaskHandle::Wait() const
	{
		if (!_state)
		{
			return;
		}

		if (ThreadPool::IsWorkerThread())
		{
			while (!_state->IsComplete())
			{
				if (!ThreadPool::TryRunCurrentThreadWork())
				{
					ZEN_CHECK_MSG(false,
						u8"TaskHandle::Wait() was called from a worker thread while the task is incomplete and no runnable work was available.");
					return;
				}
			}
			return;
		}

		if (GIsPumpingNamedThread && !_state->IsComplete())
		{
			ZEN_CHECK_MSG(false,
				u8"TaskHandle::Wait() was called while pumping a named thread queue. Named thread tasks must use dependencies or continuations instead of blocking waits.");
			return;
		}

		if (IsNamedExecutionTarget(_state->target) && !_state->IsComplete())
		{
			ZEN_CHECK_MSG(false,
				u8"TaskHandle::Wait() was called for an incomplete named thread task. Pump the target thread queue instead of blocking.");
			return;
		}

		std::unique_lock lock{ _state->mutex };
		_state->condition.wait(lock, [this]
			{
				return _state->IsComplete();
			});
	}

	TaskEvent::TaskEvent(const TaskDesc& desc)
		: _name{ desc.name }
		, _handle{ TaskHandle{ std::make_shared<TaskHandle::State>(desc.target) } }
	{
	}

	TaskHandle TaskEvent::GetHandle() const noexcept
	{
		return _handle;
	}

	bool TaskEvent::IsSignaled() const noexcept
	{
		return _handle.IsComplete();
	}

	bool TaskEvent::Signal()
	{
		if (!_handle._state)
		{
			return false;
		}
		return _handle._state->MarkComplete();
	}

	void TaskEvent::Wait() const
	{
		_handle.Wait();
	}

	TaskContinuation::TaskContinuation(TaskHandle prerequisite)
	{
		if (prerequisite.IsValid())
		{
			_prerequisites.Add(std::move(prerequisite));
		}
	}

	TaskContinuation::TaskContinuation(Span<const TaskHandle> prerequisites)
	{
		_prerequisites.Reserve(prerequisites.size());
		for (const TaskHandle& prerequisite : prerequisites)
		{
			if (prerequisite.IsValid())
			{
				_prerequisites.Add(prerequisite);
			}
		}
	}

	TaskContinuation::TaskContinuation(std::initializer_list<TaskHandle> prerequisites)
	{
		_prerequisites.Reserve(prerequisites.size());
		for (const TaskHandle& prerequisite : prerequisites)
		{
			if (prerequisite.IsValid())
			{
				_prerequisites.Add(prerequisite);
			}
		}
	}

	bool TaskContinuation::IsEmpty() const noexcept
	{
		return _prerequisites.IsEmpty();
	}

	size_t TaskContinuation::GetPrerequisiteCount() const noexcept
	{
		return _prerequisites.Num();
	}

	TaskHandle TaskContinuation::Then(TaskSystem& tasks, const TaskDesc& desc, TaskFunction function) const
	{
		if (_prerequisites.IsEmpty())
		{
			return tasks.Launch(desc, std::move(function));
		}
		if (_prerequisites.Num() == 1)
		{
			return tasks.LaunchAfter(desc, _prerequisites[0], std::move(function));
		}

		return tasks.LaunchAfter(desc, Span<const TaskHandle>{ _prerequisites.GetData(), _prerequisites.Num() }, std::move(function));
	}

	TaskContinuation WhenAll(TaskHandle prerequisite)
	{
		return TaskContinuation{ std::move(prerequisite) };
	}

	TaskContinuation WhenAll(Span<const TaskHandle> prerequisites)
	{
		return TaskContinuation{ prerequisites };
	}

	TaskContinuation WhenAll(std::initializer_list<TaskHandle> prerequisites)
	{
		return TaskContinuation{ prerequisites };
	}

	class TaskSystem::Impl final : public std::enable_shared_from_this<TaskSystem::Impl>
	{
	public:
		explicit Impl(const TaskSystemDesc& desc)
			: _threadPool{ ThreadPoolDesc{ .workerCount = desc.workerCount, .debugName = desc.debugName, .pinWorkersToCores = desc.pinWorkersToCores } }
		{
		}

		[[nodiscard]] TaskHandle Launch(const TaskDesc& desc, TaskFunction function)
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem Launch");
			const CreatedTask created{ CreateTask(desc.target, std::move(function)) };
			EnqueueTask(desc, created.task);
			return created.handle;
		}

		[[nodiscard]] TaskHandle LaunchAfter(const TaskDesc& desc, const TaskHandle& prerequisite, TaskFunction function)
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem LaunchAfter");
			const CreatedTask created{ CreateTask(desc.target, std::move(function)) };
			if (!prerequisite.IsValid() || prerequisite.IsComplete())
			{
				EnqueueTask(desc, created.task);
				return created.handle;
			}

			EnqueueWhenPrerequisiteCompletes(desc, created.task, prerequisite);
			return created.handle;
		}

		[[nodiscard]] TaskHandle LaunchAfter(const TaskDesc& desc, Span<const TaskHandle> prerequisites, TaskFunction function)
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem LaunchAfter");
			if (prerequisites.size() == 1)
			{
				return LaunchAfter(desc, prerequisites[0], std::move(function));
			}

			const CreatedTask created{ CreateTask(desc.target, std::move(function)) };
			if (prerequisites.empty())
			{
				EnqueueTask(desc, created.task);
				return created.handle;
			}

			TArray<TaskHandle> pendingPrerequisites{};
			pendingPrerequisites.Reserve(prerequisites.size());
			for (const TaskHandle& prerequisite : prerequisites)
			{
				if (prerequisite.IsValid() && !prerequisite.IsComplete())
				{
					pendingPrerequisites.Add(prerequisite);
				}
			}
			if (pendingPrerequisites.IsEmpty())
			{
				EnqueueTask(desc, created.task);
				return created.handle;
			}
			if (pendingPrerequisites.Num() == 1)
			{
				EnqueueWhenPrerequisiteCompletes(desc, created.task, pendingPrerequisites[0]);
				return created.handle;
			}

			std::shared_ptr<PendingLaunch> pending{ std::make_shared<PendingLaunch>() };
			pending->system = shared_from_this();
			pending->name = String{ desc.name };
			pending->priority = desc.priority;
			pending->target = desc.target;
			pending->task = created.task;
			pending->remaining.store(pendingPrerequisites.Num(), std::memory_order::release);

			for (const TaskHandle& prerequisite : pendingPrerequisites)
			{
				prerequisite.OnCompleted([pending]
					{
						pending->CompletePrerequisite();
					});
			}

			return created.handle;
		}

		void Shutdown()
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem Shutdown");
			_shutdownRequested.store(true, std::memory_order::release);
			CancelNamedQueues();
			_threadPool.Shutdown();
		}

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept
		{
			return _threadPool.GetWorkerCount();
		}

		[[nodiscard]] bool IsShutdownRequested() const noexcept
		{
			return _shutdownRequested.load(std::memory_order::acquire) || _threadPool.IsShutdownRequested();
		}

		void SetSingleThreaded(const bool singleThreaded) noexcept
		{
			_singleThreaded.store(singleThreaded, std::memory_order::relaxed);
		}

		[[nodiscard]] bool IsSingleThreaded() const noexcept
		{
			return _singleThreaded.load(std::memory_order::relaxed);
		}

		size_t Pump(const TaskExecutionTarget target, const size_t maxTasks)
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem Pump");
			[[maybe_unused]] const char* targetName{ GetExecutionTargetProfilerName(target) };
			ZEN_PROFILE_ZONE_TEXT(targetName, CStringLength(targetName));

			if (!IsNamedExecutionTarget(target))
			{
				return 0;
			}

			NamedQueue& queue{ _namedQueues[ToExecutionTargetIndex(target)] };
			if (!CanPumpNamedQueue(queue))
			{
				ZEN_CHECK_MSG(false, u8"TaskSystem::Pump() was called from a thread that does not own the named-thread target.");
				return 0;
			}

			size_t executed{ 0 };
			const NamedThreadPumpScope pumpScope{ target };
			while (executed < maxTasks)
			{
				std::shared_ptr<TaskItem> task{};
				if (!PopNamedTask(queue, task))
				{
					break;
				}

				if (ExecuteTask(task))
				{
					++executed;
				}
			}
			return executed;
		}

		size_t PumpAllNamedThreads(const size_t maxTasksPerTarget)
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem PumpAllNamedThreads");
			size_t executed{ 0 };
			for (size_t index{ ToExecutionTargetIndex(TaskExecutionTarget::GameThread) };
				index < ToExecutionTargetIndex(TaskExecutionTarget::Count);
				++index)
			{
				NamedQueue& queue{ _namedQueues[index] };
				if (CanPumpNamedQueue(queue))
				{
					executed += Pump(static_cast<TaskExecutionTarget>(index), maxTasksPerTarget);
				}
			}
			return executed;
		}

		void RegisterNamedThread(const TaskExecutionTarget target)
		{
			if (!IsNamedExecutionTarget(target))
			{
				ZEN_CHECK_MSG(false, u8"TaskSystem::RegisterNamedThread() requires a named-thread target.");
				return;
			}

			NamedQueue& queue{ _namedQueues[ToExecutionTargetIndex(target)] };
			std::lock_guard lock{ queue.mutex };
			const std::thread::id currentThreadId{ std::this_thread::get_id() };
			if (queue.ownerThreadId != std::thread::id{} && queue.ownerThreadId != currentThreadId)
			{
				ZEN_CHECK_MSG(false, u8"TaskSystem::RegisterNamedThread() target is already owned by another thread.");
				return;
			}
			queue.ownerThreadId = currentThreadId;
		}

		void UnregisterNamedThread(const TaskExecutionTarget target)
		{
			if (!IsNamedExecutionTarget(target))
			{
				ZEN_CHECK_MSG(false, u8"TaskSystem::UnregisterNamedThread() requires a named-thread target.");
				return;
			}

			NamedQueue& queue{ _namedQueues[ToExecutionTargetIndex(target)] };
			std::lock_guard lock{ queue.mutex };
			const std::thread::id currentThreadId{ std::this_thread::get_id() };
			if (queue.ownerThreadId != std::thread::id{} && queue.ownerThreadId != currentThreadId)
			{
				ZEN_CHECK_MSG(false, u8"TaskSystem::UnregisterNamedThread() target is owned by another thread.");
				return;
			}
			queue.ownerThreadId = {};
		}

		[[nodiscard]] size_t GetPendingNamedTaskCount(const TaskExecutionTarget target) const
		{
			if (!IsNamedExecutionTarget(target))
			{
				return 0;
			}

			const NamedQueue& queue{ _namedQueues[ToExecutionTargetIndex(target)] };
			std::lock_guard lock{ queue.mutex };
			size_t count{ 0 };
			for (const std::deque<std::shared_ptr<TaskItem>>& priorityQueue : queue.workItems)
			{
				for (const std::shared_ptr<TaskItem>& task : priorityQueue)
				{
					if (task && !task->state.IsComplete())
					{
						++count;
					}
				}
			}
			return count;
		}

	private:
		struct TaskItem final
		{
			String name{ u8"Task" };
			TaskFunction function{};
			TaskHandle::State state{};
			[[maybe_unused]] PlatformInstant enqueuedAt{};
		};

		struct NamedQueue final
		{
			mutable std::mutex mutex{};
			std::thread::id ownerThreadId{};
			std::array<std::deque<std::shared_ptr<TaskItem>>, static_cast<size_t>(TaskPriority::Count)> workItems{};
		};

		struct CreatedTask final
		{
			TaskHandle handle{};
			std::shared_ptr<TaskItem> task{};
		};

		struct PendingLaunch final
		{
			void CompletePrerequisite()
			{
				if (remaining.fetch_sub(1, std::memory_order::acq_rel) != 1)
				{
					return;
				}

				TryEnqueueOrCancel(system, TaskDesc{ .name = name, .priority = priority, .target = target }, task);
			}

			std::weak_ptr<Impl> system{};
			String name{};
			TaskPriority priority{ TaskPriority::Normal };
			TaskExecutionTarget target{ TaskExecutionTarget::Worker };
			std::shared_ptr<TaskItem> task{};
			std::atomic<size_t> remaining{ 0 };
		};

		static void TryEnqueueOrCancel(
			const std::weak_ptr<Impl>& system,
			const TaskDesc& desc,
			const std::shared_ptr<TaskItem>& task)
		{
			if (std::shared_ptr<Impl> impl{ system.lock() })
			{
				impl->EnqueueTask(desc, task);
				return;
			}

			// TaskSystem が先に破棄された場合、後続 task は実行できない。
			// 待機中の handle を永久に未完了にしないため、Cancelled として通知する。
			[[maybe_unused]] const bool cancelled{ task->state.MarkCancelled() };
		}

		[[nodiscard]] CreatedTask CreateTask(const TaskExecutionTarget target, TaskFunction function)
		{
			std::shared_ptr<TaskItem> task{ std::make_shared<TaskItem>() };
			task->state.target = target;
			task->function = std::move(function);
			std::shared_ptr<TaskHandle::State> handleState{ task, std::addressof(task->state) };

			return CreatedTask
			{
				.handle = TaskHandle{ std::move(handleState) },
				.task = std::move(task)
			};
		}

		void EnqueueTask(const TaskDesc& desc, std::shared_ptr<TaskItem> task)
		{
			ZEN_PROFILE_ZONE_NAMED("TaskSystem Enqueue");
			if (!task || task->state.IsComplete())
			{
				return;
			}

			task->name = String{ desc.name.empty() ? StringView{ u8"Task" } : desc.name };
			if constexpr (ZEN_PROFILE_ACTIVE != 0)
			{
				task->enqueuedAt = PlatformInstant::Now();
			}

			if (_shutdownRequested.load(std::memory_order::acquire) || _threadPool.IsShutdownRequested())
			{
				task->function = nullptr;
				[[maybe_unused]] const bool cancelled{ task->state.MarkCancelled() };
				return;
			}

			if (IsNamedExecutionTarget(desc.target))
			{
				NamedQueue& queue{ _namedQueues[ToExecutionTargetIndex(desc.target)] };
				{
					std::lock_guard lock{ queue.mutex };
					queue.workItems[static_cast<size_t>(desc.priority)].emplace_back(std::move(task));
				}
				return;
			}

			_threadPool.Enqueue(ThreadPoolWorkDesc{ .name = desc.name, .priority = desc.priority }, [task = std::move(task)]() mutable
				{
					[[maybe_unused]] const bool executed{ ExecuteTask(task) };
				});
		}

		void EnqueueWhenPrerequisiteCompletes(const TaskDesc& desc, std::shared_ptr<TaskItem> task, const TaskHandle& prerequisite)
		{
			std::weak_ptr<Impl> system{ shared_from_this() };
			String name{ desc.name };
			const TaskPriority priority{ desc.priority };
			const TaskExecutionTarget target{ desc.target };

			prerequisite.OnCompleted([system = std::move(system), name = std::move(name), priority, target, task = std::move(task)]
				{
					TryEnqueueOrCancel(system, TaskDesc{ .name = name, .priority = priority, .target = target }, task);
				});
		}

		[[nodiscard]] static bool ExecuteTask(const std::shared_ptr<TaskItem>& task)
		{
			if (!task || !task->state.MarkRunning())
			{
				return false;
			}

			ZEN_PROFILE_ZONE_NAMED("TaskSystem Task");
			ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(task->name.GetData()), task->name.Len());
			[[maybe_unused]] const char* targetName{ GetExecutionTargetProfilerName(task->state.target) };
			ZEN_PROFILE_ZONE_TEXT(targetName, CStringLength(targetName));

			if constexpr (ZEN_PROFILE_ACTIVE != 0)
			{
				const PlatformInstant startTime{ PlatformInstant::Now() };
				const int64_t queueWaitUs{ static_cast<int64_t>(startTime.DurationSince(task->enqueuedAt).AsNanoSeconds() / 1'000u) };
				ZEN_PROFILE_PLOT("TaskSystem Queue Wait us", queueWaitUs);
			}

			task->function();
			task->function = nullptr;
			[[maybe_unused]] const bool completed{ task->state.MarkComplete() };
			return true;
		}

		[[nodiscard]] static bool CanPumpNamedQueue(NamedQueue& queue)
		{
			std::lock_guard lock{ queue.mutex };
			return queue.ownerThreadId == std::thread::id{}
				|| queue.ownerThreadId == std::this_thread::get_id();
		}

		static bool PopNamedTask(NamedQueue& queue, std::shared_ptr<TaskItem>& outTask)
		{
			std::lock_guard lock{ queue.mutex };
			for (std::deque<std::shared_ptr<TaskItem>>& priorityQueue : queue.workItems)
			{
				if (!priorityQueue.empty())
				{
					outTask = std::move(priorityQueue.front());
					priorityQueue.pop_front();
					return true;
				}
			}
			return false;
		}

		void CancelNamedQueues()
		{
			for (NamedQueue& queue : _namedQueues)
			{
				for (;;)
				{
					std::shared_ptr<TaskItem> task{};
					if (!PopNamedTask(queue, task))
					{
						break;
					}
					task->function = nullptr;
					[[maybe_unused]] const bool cancelled{ task->state.MarkCancelled() };
				}
			}
		}

		ThreadPool _threadPool;
		std::array<NamedQueue, ToExecutionTargetIndex(TaskExecutionTarget::Count)> _namedQueues{};
		std::atomic<bool> _shutdownRequested{ false };
		std::atomic<bool> _singleThreaded{ false }; // デバッグ用: TaskGroup/ParallelFor を inline 実行
	};

	TaskSystem::TaskSystem(const TaskSystemDesc& desc)
		: _impl{ std::make_shared<Impl>(desc) }
	{
	}

	TaskSystem::~TaskSystem() = default;

	TaskHandle TaskSystem::Launch(const TaskDesc& desc, TaskFunction function)
	{
		return _impl->Launch(desc, std::move(function));
	}

	TaskHandle TaskSystem::LaunchAfter(const TaskDesc& desc, TaskHandle prerequisite, TaskFunction function)
	{
		return _impl->LaunchAfter(desc, prerequisite, std::move(function));
	}

	TaskHandle TaskSystem::LaunchAfter(const TaskDesc& desc, Span<const TaskHandle> prerequisites, TaskFunction function)
	{
		return _impl->LaunchAfter(desc, prerequisites, std::move(function));
	}

	TaskHandle TaskSystem::Submit(TaskGraph& graph, TaskGraphEvent* completionEvent)
	{
		return graph.Submit(*this, completionEvent);
	}

	size_t TaskSystem::Pump(const TaskExecutionTarget target, const size_t maxTasks)
	{
		return _impl->Pump(target, maxTasks);
	}

	size_t TaskSystem::PumpAllNamedThreads(const size_t maxTasksPerTarget)
	{
		return _impl->PumpAllNamedThreads(maxTasksPerTarget);
	}

	void TaskSystem::RegisterNamedThread(const TaskExecutionTarget target)
	{
		_impl->RegisterNamedThread(target);
	}

	void TaskSystem::UnregisterNamedThread(const TaskExecutionTarget target)
	{
		_impl->UnregisterNamedThread(target);
	}

	size_t TaskSystem::GetPendingNamedTaskCount(const TaskExecutionTarget target) const
	{
		return _impl->GetPendingNamedTaskCount(target);
	}

	bool TaskSystem::HasPendingNamedTasks(const TaskExecutionTarget target) const
	{
		return GetPendingNamedTaskCount(target) != 0;
	}

	void TaskSystem::Shutdown()
	{
		_impl->Shutdown();
	}

	void TaskSystem::SetSingleThreaded(const bool singleThreaded) noexcept
	{
		_impl->SetSingleThreaded(singleThreaded);
	}

	bool TaskSystem::IsSingleThreaded() const noexcept
	{
		return _impl->IsSingleThreaded();
	}

	uint32_t TaskSystem::GetWorkerCount() const noexcept
	{
		return _impl->GetWorkerCount();
	}

	bool TaskSystem::IsShutdownRequested() const noexcept
	{
		return _impl->IsShutdownRequested();
	}

	bool TaskSystem::IsNamedThreadTarget(const TaskExecutionTarget target) noexcept
	{
		return IsNamedExecutionTarget(target);
	}

	bool TaskSystem::IsPumpingNamedThread() noexcept
	{
		return GIsPumpingNamedThread;
	}

	TaskExecutionTarget TaskSystem::GetCurrentNamedThreadTarget() noexcept
	{
		return GPumpingNamedThreadTarget;
	}

	bool TaskSystem::IsWorkerThread() noexcept
	{
		return ThreadPool::IsWorkerThread();
	}

	uint32_t TaskSystem::GetCurrentWorkerIndex() noexcept
	{
		return ThreadPool::GetCurrentWorkerIndex();
	}

	uint32_t TaskSystem::GetRecommendedWorkerCount() noexcept
	{
		return ThreadPool::GetRecommendedWorkerCount();
	}

	ScopedNamedThread::ScopedNamedThread(TaskSystem& tasks, const TaskExecutionTarget target)
		: _tasks{ &tasks }
		, _target{ target }
	{
		_tasks->RegisterNamedThread(_target);
	}

	ScopedNamedThread::~ScopedNamedThread()
	{
		Reset();
	}

	ScopedNamedThread::ScopedNamedThread(ScopedNamedThread&& other) noexcept
		: _tasks{ std::exchange(other._tasks, nullptr) }
		, _target{ std::exchange(other._target, TaskExecutionTarget::Count) }
	{
	}

	ScopedNamedThread& ScopedNamedThread::operator=(ScopedNamedThread&& other) noexcept
	{
		if (this != &other)
		{
			Reset();
			_tasks = std::exchange(other._tasks, nullptr);
			_target = std::exchange(other._target, TaskExecutionTarget::Count);
		}
		return *this;
	}

	void ScopedNamedThread::Reset()
	{
		if (_tasks)
		{
			_tasks->UnregisterNamedThread(_target);
			_tasks = nullptr;
			_target = TaskExecutionTarget::Count;
		}
	}

	TaskToken::TaskToken(TaskGraph& graph, const uint32_t index) noexcept
		: _graph{ &graph }
		, _index{ index }
	{
	}

	void TaskToken::Precedes(TaskToken& token)
	{
		if (!ZEN_VERIFY_MSG(_graph != nullptr, u8"Invalid TaskToken cannot create a dependency."))
		{
			return;
		}
		if (!ZEN_VERIFY_MSG(token._graph == _graph, u8"TaskToken dependencies must belong to the same TaskGraph."))
		{
			return;
		}
		_graph->AddDependency(_index, token._index);
	}

	void TaskToken::Follows(TaskToken& token)
	{
		if (!ZEN_VERIFY_MSG(_graph != nullptr, u8"Invalid TaskToken cannot create a dependency."))
		{
			return;
		}
		if (!ZEN_VERIFY_MSG(token._graph == _graph, u8"TaskToken dependencies must belong to the same TaskGraph."))
		{
			return;
		}
		_graph->AddDependency(token._index, _index);
	}

	bool TaskToken::IsValid() const noexcept
	{
		return _graph != nullptr;
	}

	TaskGraphEvent::TaskGraphEvent(StringView name)
		: _name{ name.empty() ? StringView{ u8"TaskGraphEvent" } : name }
	{
	}

	bool TaskGraphEvent::IsValid() const noexcept
	{
		return _handle.IsValid();
	}

	bool TaskGraphEvent::IsSignaled() const noexcept
	{
		return _handle.IsComplete();
	}

	TaskHandle TaskGraphEvent::GetHandle() const noexcept
	{
		return _handle;
	}

	void TaskGraphEvent::OnCompleted(TaskCompletionCallback callback) const
	{
		_handle.OnCompleted(std::move(callback));
	}

	void TaskGraphEvent::Wait() const
	{
		_handle.Wait();
	}

	void TaskGraphEvent::Bind(TaskHandle handle)
	{
		if (!ZEN_VERIFY_MSG(!_bound, u8"TaskGraphEvent is already bound to a submitted graph."))
		{
			return;
		}
		_handle = std::move(handle);
		_bound = true;
	}

	TaskGraph::TaskGraph(StringView name)
		: _name{ name }
	{
	}

	void TaskGraph::Reset(StringView name)
	{
		if (!ZEN_VERIFY_MSG(!_submitted, u8"Submitted TaskGraph cannot be reset."))
		{
			return;
		}
		_name = String{ name };
		_nodes.Reset();
		_submitted = false;
	}

	TaskToken TaskGraph::AddTask(const TaskDesc& desc, TaskFunction function)
	{
		if (!ZEN_VERIFY_MSG(!_submitted, u8"Submitted TaskGraph cannot add more tasks."))
		{
			return {};
		}

		Node node{};
		node.name = String{ desc.name.empty() ? StringView{ u8"Task" } : desc.name };
		node.priority = desc.priority;
		node.target = desc.target;
		node.function = std::move(function);

		const uint32_t index{ static_cast<uint32_t>(_nodes.Num()) };
		_nodes.Add(std::move(node));
		return TaskToken{ *this, index };
	}

	TaskHandle TaskGraph::Submit(TaskSystem& tasks, TaskGraphEvent* completionEvent)
	{
		ZEN_PROFILE_ZONE_NAMED("TaskGraph Submit");
		if (!_name.empty())
		{
			ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(_name.GetData()), _name.Len());
		}

		if (!ZEN_VERIFY_MSG(!_submitted, u8"TaskGraph cannot be submitted more than once."))
		{
			return {};
		}
		_submitted = true;

		if (_nodes.IsEmpty())
		{
			TaskEvent completed{ TaskDesc{ .name = _name.empty() ? StringView{ u8"TaskGraph" } : StringView{ _name } } };
			[[maybe_unused]] const bool signaled{ completed.Signal() };
			TaskHandle handle{ completed.GetHandle() };
			if (completionEvent)
			{
				completionEvent->Bind(handle);
			}
			return handle;
		}

		TArray<TaskHandle> handles{};
		handles.Resize(_nodes.Num());
		TArray<uint32_t> remainingPrerequisites{};
		remainingPrerequisites.Resize(_nodes.Num());
		TArray<uint32_t> ready{};

		for (uint32_t index{ 0 }; index < static_cast<uint32_t>(_nodes.Num()); ++index)
		{
			const Node& node{ _nodes[index] };
			remainingPrerequisites[index] = static_cast<uint32_t>(node.prerequisites.Num());
			if (node.prerequisites.IsEmpty())
			{
				ready.Add(index);
			}
		}

		uint32_t launchedCount{ 0 };
		while (!ready.IsEmpty())
		{
			const uint32_t index{ ready.Pop() };
			Node& node{ _nodes[index] };

			const TaskDesc desc{ .name = StringView{ node.name }, .priority = node.priority, .target = node.target };
			if (node.prerequisites.IsEmpty())
			{
				handles[index] = tasks.Launch(desc, std::move(node.function));
			}
			else if (node.prerequisites.Num() == 1)
			{
				handles[index] = tasks.LaunchAfter(
					desc,
					handles[node.prerequisites[0]],
					std::move(node.function));
			}
			else
			{
				TArray<TaskHandle> prerequisites{};
				prerequisites.Reserve(node.prerequisites.Num());
				for (const uint32_t prerequisiteIndex : node.prerequisites)
				{
					prerequisites.Add(handles[prerequisiteIndex]);
				}

				handles[index] = tasks.LaunchAfter(
					desc,
					Span<const TaskHandle>{ prerequisites.GetData(), prerequisites.Num() },
					std::move(node.function));
			}
			++launchedCount;

			for (const uint32_t dependentIndex : node.dependents)
			{
				uint32_t& remaining{ remainingPrerequisites[dependentIndex] };
				ZEN_ASSERT(remaining > 0);
				--remaining;
				if (remaining == 0)
				{
					ready.Add(dependentIndex);
				}
			}
		}

		if (!ZEN_VERIFY_MSG(launchedCount == _nodes.Num(), u8"TaskGraph contains a cycle or unreachable dependency."))
		{
			return {};
		}

		TArray<TaskHandle> leafHandles{};
		leafHandles.Reserve(_nodes.Num());
		for (uint32_t index{ 0 }; index < static_cast<uint32_t>(_nodes.Num()); ++index)
		{
			if (_nodes[index].dependents.IsEmpty())
			{
				leafHandles.Add(handles[index]);
			}
		}

		if (!ZEN_VERIFY_MSG(!leafHandles.IsEmpty(), u8"TaskGraph must have at least one leaf task."))
		{
			return {};
		}

		TaskHandle completionHandle{};
		if (leafHandles.Num() == 1)
		{
			completionHandle = leafHandles[0];
		}
		else
		{
			completionHandle = tasks.LaunchAfter(
				TaskDesc{ .name = _name.empty() ? StringView{ u8"TaskGraph.Complete" } : StringView{ _name } },
				Span<const TaskHandle>{ leafHandles.GetData(), leafHandles.Num() },
				[]
				{
				});
		}
		if (completionEvent)
		{
			completionEvent->Bind(completionHandle);
		}
		return completionHandle;
	}

	bool TaskGraph::IsEmpty() const noexcept
	{
		return _nodes.IsEmpty();
	}

	bool TaskGraph::IsSubmitted() const noexcept
	{
		return _submitted;
	}

	size_t TaskGraph::GetTaskCount() const noexcept
	{
		return _nodes.Num();
	}

	void TaskGraph::AddDependency(const uint32_t prerequisite, const uint32_t dependent)
	{
		if (!ZEN_VERIFY_MSG(!_submitted, u8"Submitted TaskGraph cannot add more dependencies."))
		{
			return;
		}
		if (!ZEN_VERIFY_MSG(prerequisite < _nodes.Num(), u8"TaskGraph prerequisite index is out of range."))
		{
			return;
		}
		if (!ZEN_VERIFY_MSG(dependent < _nodes.Num(), u8"TaskGraph dependent index is out of range."))
		{
			return;
		}
		if (!ZEN_VERIFY_MSG(prerequisite != dependent, u8"TaskGraph task cannot depend on itself."))
		{
			return;
		}

		TArray<uint32_t>& prerequisites{ _nodes[dependent].prerequisites };
		if (prerequisites.Contains(prerequisite))
		{
			return;
		}
		if (!ZEN_VERIFY_MSG(!HasPath(dependent, prerequisite), u8"TaskGraph dependency would create a cycle."))
		{
			return;
		}

		prerequisites.Add(prerequisite);
		_nodes[prerequisite].dependents.Add(dependent);
	}

	bool TaskGraph::HasPath(const uint32_t from, const uint32_t target) const
	{
		TArray<uint8_t> visited{};
		visited.Resize(_nodes.Num());
		TArray<uint32_t> stack{};
		stack.Add(from);

		while (!stack.IsEmpty())
		{
			const uint32_t index{ stack.Pop() };
			if (index == target)
			{
				return true;
			}
			if (visited[index] != 0)
			{
				continue;
			}

			visited[index] = 1;
			for (const uint32_t dependentIndex : _nodes[index].dependents)
			{
				stack.Add(dependentIndex);
			}
		}
		return false;
	}

	TaskGroup::TaskGroup(TaskSystem& tasks) noexcept
		: _tasks{ &tasks }
	{
	}

	TaskGroup::~TaskGroup()
	{
		Wait();
	}

	void TaskGroup::Launch(const TaskDesc& desc, TaskFunction function)
	{
		if (desc.target == TaskExecutionTarget::Worker
			&& (TaskSystem::IsWorkerThread() || _tasks->IsSingleThreaded()))
		{
			ZEN_PROFILE_ZONE_NAMED("TaskGroup Inline Task");
			ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(desc.name.GetData()), desc.name.Len());
			function();

			TaskEvent completed{ desc };
			[[maybe_unused]] const bool signaled{ completed.Signal() };
			_handles.push_back(completed.GetHandle());
			return;
		}

		_handles.push_back(_tasks->Launch(desc, std::move(function)));
	}

	void TaskGroup::Add(TaskHandle handle)
	{
		if (handle.IsValid())
		{
			_handles.push_back(std::move(handle));
		}
	}

	void TaskGroup::Wait()
	{
		for (const TaskHandle& handle : _handles)
		{
			handle.Wait();
		}
	}

	size_t TaskGroup::GetTaskCount() const noexcept
	{
		return _handles.Num();
	}

	bool TaskGroup::IsComplete() const noexcept
	{
		for (const TaskHandle& handle : _handles)
		{
			if (!handle.IsComplete())
			{
				return false;
			}
		}
		return true;
	}

	TaskPipe::TaskPipe(TaskSystem& tasks, const TaskDesc& desc)
		: _tasks{ &tasks }
		, _name{ desc.name.empty() ? StringView{ u8"TaskPipe" } : desc.name }
	{
	}

	TaskHandle TaskPipe::Launch(const TaskDesc& desc, TaskFunction function)
	{
		std::lock_guard lock{ _mutex };

		const TaskDesc taskDesc{ .name = desc.name.empty() ? StringView{ _name } : desc.name, .priority = desc.priority, .target = desc.target };
		TaskHandle handle{};
		if (taskDesc.target == TaskExecutionTarget::Worker && TaskSystem::IsWorkerThread() && (!_tail.IsValid() || _tail.IsComplete()))
		{
			ZEN_PROFILE_ZONE_NAMED("TaskPipe Inline Task");
			ZEN_PROFILE_ZONE_NAME(reinterpret_cast<const char*>(taskDesc.name.GetData()), taskDesc.name.Len());
			function();

			TaskEvent completed{ taskDesc };
			[[maybe_unused]] const bool signaled{ completed.Signal() };
			handle = completed.GetHandle();
			_tail = handle;
			return handle;
		}

		if (_tail.IsValid())
		{
			handle = _tasks->LaunchAfter(taskDesc, _tail, std::move(function));
		}
		else
		{
			handle = _tasks->Launch(taskDesc, std::move(function));
		}

		_tail = handle;
		return handle;
	}

	void TaskPipe::Wait() const
	{
		TaskHandle tail{};
		{
			std::lock_guard lock{ _mutex };
			tail = _tail;
		}
		tail.Wait();
	}

	bool TaskPipe::IsComplete() const noexcept
	{
		std::lock_guard lock{ _mutex };
		return _tail.IsComplete();
	}
}
