#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/CoreApi.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/ThreadPool.h>

#include <cstdint>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

namespace zen
{
	using TaskFunction = InplaceFunction<void(), 128>;
	using TaskCompletionCallback = InplaceFunction<void(), 128>;

	enum class TaskStatus : uint8_t
	{
		Pending,
		Running,
		Completed,
		Cancelled
	};

	enum class TaskExecutionTarget : uint8_t
	{
		Worker,

		// Named-thread targets are not part of the worker stealing domain.
		// They run only when the owning thread explicitly calls TaskSystem::Pump().
		GameThread,
		RenderThread,
		RhiThread,

		Count
	};

	struct TaskDesc final
	{
		StringView name{ u8"Task" };
		TaskPriority priority{ TaskPriority::Normal };
		TaskExecutionTarget target{ TaskExecutionTarget::Worker };
	};

	struct TaskSystemDesc final
	{
		uint32_t workerCount{ 0 };
		StringView debugName{ u8"TaskSystem" };
		bool pinWorkersToCores{ false };
	};

	class TaskGraph;
	class TaskGraphEvent;
	class TaskSystem;
	class TaskContinuation;
	class TaskToken;
	template <typename T>
	class TTask;

	class ZNCORE_API TaskHandle final
	{
	public:
		TaskHandle() = default;

		[[nodiscard]] bool IsValid() const noexcept;
		[[nodiscard]] bool IsComplete() const noexcept;
		[[nodiscard]] bool IsCancelled() const noexcept;
		[[nodiscard]] TaskStatus GetStatus() const noexcept;
		[[nodiscard]] bool Cancel() const;
		void OnCompleted(TaskCompletionCallback callback) const;

		/**
		* 完了を待つ。待ち方は「引き取り実行」:
		* - 相手がワーカー宛てで、キューに入っていて未着手なら、呼び出しスレッドでその場で実行する
		*   (= ワーカー宛てのタスクは、それを待っているスレッドでも走る。ワーカーの番号には依存しないこと)。
		* - 前提待ち(LaunchAfter)なら、未着手の前提を先に引き取ってから相手を実行する。
		* - 別のスレッドが実行中なら、完了まで待つ(ワーカーからでも待ってよい)。
		* - 待つ間に、相手とその前提以外の仕事は実行しない。
		*
		* 次の待ちは CHECK を出して待たずに戻る:
		* - named thread 宛ての未完了タスク(持ち主が Pump() して進める)。named thread のキューを Pump 中の待ち。
		* - ワーカーが、誰も実行していない物(未発火の TaskEvent と、その後ろのタスク)を待つ。
		*   ワーカーが塞がったままになるので、LaunchAfter / OnCompleted で繋ぐこと。
		*/
		void Wait() const;

	private:
		struct State;

		explicit TaskHandle(std::shared_ptr<State> state) noexcept;

		// 未着手なら呼び出しスレッドで実行して true。待たない。
		[[nodiscard]] bool TryRetract() const;

		std::shared_ptr<State> _state{};

		friend class TaskSystem;
		friend class TaskContinuation;
		friend class TaskEvent;
		friend class TaskGroup;
	};

	template <typename T>
	class TTask final
	{
	public:
		using ResultType = T;

		TTask() = default;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return _handle.IsValid();
		}

		[[nodiscard]] bool IsComplete() const noexcept
		{
			return _handle.IsComplete();
		}

		[[nodiscard]] bool IsCancelled() const noexcept
		{
			return _handle.IsCancelled();
		}

		[[nodiscard]] TaskStatus GetStatus() const noexcept
		{
			return _handle.GetStatus();
		}

		[[nodiscard]] bool Cancel() const
		{
			return _handle.Cancel();
		}

		// Follows TaskHandle::Wait() rules. Prefer continuations when consuming results on workers.
		void Wait() const
		{
			_handle.Wait();
		}

		[[nodiscard]] TaskHandle GetHandle() const noexcept
		{
			return _handle;
		}

		// GetResult() may wait. On worker threads, use TryGetResult() or a continuation
		// unless the task is already known to be complete.
		[[nodiscard]] T& GetResult()
		{
			Wait();
			ZEN_ASSERT(_state != nullptr);
			ZEN_ASSERT(!_handle.IsCancelled());
			ZEN_ASSERT(_state->result.has_value());
			return *_state->result;
		}

		// GetResult() may wait. On worker threads, use TryGetResult() or a continuation
		// unless the task is already known to be complete.
		[[nodiscard]] const T& GetResult() const
		{
			Wait();
			ZEN_ASSERT(_state != nullptr);
			ZEN_ASSERT(!_handle.IsCancelled());
			ZEN_ASSERT(_state->result.has_value());
			return *_state->result;
		}

		[[nodiscard]] T* TryGetResult()
		{
			if (!_handle.IsComplete() || !_state || _handle.IsCancelled() || !_state->result.has_value())
			{
				return nullptr;
			}
			return std::addressof(*_state->result);
		}

		[[nodiscard]] const T* TryGetResult() const
		{
			if (!_handle.IsComplete() || !_state || _handle.IsCancelled() || !_state->result.has_value())
			{
				return nullptr;
			}
			return std::addressof(*_state->result);
		}

	private:
		struct State final
		{
			std::optional<T> result{};
		};

		TTask(TaskHandle handle, std::shared_ptr<State> state) noexcept
			: _handle{ std::move(handle) }
			, _state{ std::move(state) }
		{
		}

		TaskHandle _handle{};
		std::shared_ptr<State> _state{};

		friend class TaskSystem;
		friend class TaskContinuation;
	};

	// One-shot completion point. Useful for external IO/GPU fences and future await adapters.
	class ZNCORE_API TaskEvent final
	{
	public:
		explicit TaskEvent(const TaskDesc& desc = {});

		TaskEvent(const TaskEvent&) = delete;
		TaskEvent& operator=(const TaskEvent&) = delete;

		[[nodiscard]] TaskHandle GetHandle() const noexcept;
		[[nodiscard]] bool IsSignaled() const noexcept;

		// Returns true only for the first signal.
		bool Signal();
		void Wait() const;

	private:
		String _name{};
		TaskHandle _handle{};
	};

	class ZNCORE_API TaskContinuation final
	{
	public:
		TaskContinuation() = default;
		explicit TaskContinuation(TaskHandle prerequisite);
		explicit TaskContinuation(Span<const TaskHandle> prerequisites);
		TaskContinuation(std::initializer_list<TaskHandle> prerequisites);

		[[nodiscard]] bool IsEmpty() const noexcept;
		[[nodiscard]] size_t GetPrerequisiteCount() const noexcept;
		[[nodiscard]] TaskHandle Then(TaskSystem& tasks, const TaskDesc& desc, TaskFunction function) const;

		template <typename Function>
		[[nodiscard]] auto ThenTask(TaskSystem& tasks, const TaskDesc& desc, Function&& function) const
			-> TTask<std::remove_cvref_t<std::invoke_result_t<std::decay_t<Function>&>>>;

	private:
		TArray<TaskHandle> _prerequisites{};
	};

	[[nodiscard]] ZNCORE_API TaskContinuation WhenAll(TaskHandle prerequisite);
	[[nodiscard]] ZNCORE_API TaskContinuation WhenAll(Span<const TaskHandle> prerequisites);
	[[nodiscard]] ZNCORE_API TaskContinuation WhenAll(std::initializer_list<TaskHandle> prerequisites);

	class ZNCORE_API TaskSystem final
	{
	public:
		explicit TaskSystem(const TaskSystemDesc& desc = {});
		~TaskSystem();

		TaskSystem(const TaskSystem&) = delete;
		TaskSystem& operator=(const TaskSystem&) = delete;

		[[nodiscard]] TaskHandle Launch(const TaskDesc& desc, TaskFunction function);
		[[nodiscard]] TaskHandle LaunchAfter(const TaskDesc& desc, TaskHandle prerequisite, TaskFunction function);
		[[nodiscard]] TaskHandle LaunchAfter(const TaskDesc& desc, Span<const TaskHandle> prerequisites, TaskFunction function);
		[[nodiscard]] TaskHandle Submit(TaskGraph& graph, TaskGraphEvent* completionEvent = nullptr);

		// Pump runs queued work for a named-thread target on the calling thread.
		// Worker tasks are never executed by Pump(), and worker stealing never executes named-thread work.
		size_t Pump(TaskExecutionTarget target, size_t maxTasks = static_cast<size_t>(-1));
		size_t PumpAllNamedThreads(size_t maxTasksPerTarget = static_cast<size_t>(-1));

		// Optional ownership guard for named-thread targets. If a target is registered,
		// only the registered thread is allowed to pump it.
		void RegisterNamedThread(TaskExecutionTarget target);
		void UnregisterNamedThread(TaskExecutionTarget target);

		[[nodiscard]] size_t GetPendingNamedTaskCount(TaskExecutionTarget target) const;
		[[nodiscard]] bool HasPendingNamedTasks(TaskExecutionTarget target) const;

		template <typename Function>
		[[nodiscard]] auto LaunchTask(const TaskDesc& desc, Function&& function)
			-> TTask<std::remove_cvref_t<std::invoke_result_t<std::decay_t<Function>&>>>
		{
			using CallableType = std::decay_t<Function>;
			using ResultType = std::remove_cvref_t<std::invoke_result_t<CallableType&>>;
			static_assert(!std::is_void_v<ResultType>, "Use Launch for void tasks.");

			std::shared_ptr<typename TTask<ResultType>::State> state{ std::make_shared<typename TTask<ResultType>::State>() };
			TaskHandle handle{ Launch(desc, [state, callable = CallableType{ std::forward<Function>(function) }]() mutable
				{
					state->result.emplace(std::invoke(callable));
				}) };

			return TTask<ResultType>{ std::move(handle), std::move(state) };
		}

		void Shutdown();

		/**
		* デバッグ用の単一スレッドモード。true の間、TaskGroup::Launch と ParallelFor は worker へ
		* fork せず呼び出しスレッドで inline 実行する(データ競合の切り分け・決定的な再現用)。
		* false のときも、待っているスレッドが未着手の子を引き取って実行することはある(TaskHandle::Wait)。
		* Launch/LaunchAfter/TaskGraph の挙動は変えない。切替はフレーム境界で行うこと。
		*/
		void SetSingleThreaded(bool singleThreaded) noexcept;
		[[nodiscard]] bool IsSingleThreaded() const noexcept;

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept;
		[[nodiscard]] bool IsShutdownRequested() const noexcept;

		[[nodiscard]] static bool IsNamedThreadTarget(TaskExecutionTarget target) noexcept;
		[[nodiscard]] static bool IsPumpingNamedThread() noexcept;
		[[nodiscard]] static TaskExecutionTarget GetCurrentNamedThreadTarget() noexcept;
		[[nodiscard]] static bool IsWorkerThread() noexcept;
		[[nodiscard]] static uint32_t GetCurrentWorkerIndex() noexcept;
		[[nodiscard]] static uint32_t GetRecommendedWorkerCount() noexcept;

	private:
		class Impl;

		std::shared_ptr<Impl> _impl;
	};

	class ZNCORE_API ScopedNamedThread final
	{
	public:
		ScopedNamedThread(TaskSystem& tasks, TaskExecutionTarget target);
		~ScopedNamedThread();

		ScopedNamedThread(const ScopedNamedThread&) = delete;
		ScopedNamedThread& operator=(const ScopedNamedThread&) = delete;

		ScopedNamedThread(ScopedNamedThread&& other) noexcept;
		ScopedNamedThread& operator=(ScopedNamedThread&& other) noexcept;

		void Reset();

	private:
		TaskSystem* _tasks{};
		TaskExecutionTarget _target{ TaskExecutionTarget::Count };
	};

	template <typename Function>
	auto TaskContinuation::ThenTask(TaskSystem& tasks, const TaskDesc& desc, Function&& function) const
		-> TTask<std::remove_cvref_t<std::invoke_result_t<std::decay_t<Function>&>>>
	{
		using CallableType = std::decay_t<Function>;
		using ResultType = std::remove_cvref_t<std::invoke_result_t<CallableType&>>;
		static_assert(!std::is_void_v<ResultType>, "Use Then for void continuations.");

		std::shared_ptr<typename TTask<ResultType>::State> state{ std::make_shared<typename TTask<ResultType>::State>() };
		TaskHandle handle{ Then(tasks, desc, [state, callable = CallableType{ std::forward<Function>(function) }]() mutable
			{
				state->result.emplace(std::invoke(callable));
			}) };

		return TTask<ResultType>{ std::move(handle), std::move(state) };
	}

	class ZNCORE_API TaskToken final
	{
	public:
		TaskToken() = default;

		template <typename... Tokens>
		void Precedes(Tokens&... tokens)
		{
			(Precedes(tokens), ...);
		}

		void Precedes(TaskToken& token);

		template <typename... Tokens>
		void Follows(Tokens&... tokens)
		{
			(Follows(tokens), ...);
		}

		void Follows(TaskToken& token);

		[[nodiscard]] bool IsValid() const noexcept;

	private:
		explicit TaskToken(TaskGraph& graph, uint32_t index) noexcept;

		TaskGraph* _graph{};
		uint32_t _index{};

		friend class TaskGraph;
	};

	class ZNCORE_API TaskGraphEvent final
	{
	public:
		explicit TaskGraphEvent(StringView name = u8"TaskGraphEvent");

		TaskGraphEvent(const TaskGraphEvent&) = delete;
		TaskGraphEvent& operator=(const TaskGraphEvent&) = delete;

		TaskGraphEvent(TaskGraphEvent&&) noexcept = default;
		TaskGraphEvent& operator=(TaskGraphEvent&&) noexcept = default;

		[[nodiscard]] bool IsValid() const noexcept;
		[[nodiscard]] bool IsSignaled() const noexcept;
		[[nodiscard]] TaskHandle GetHandle() const noexcept;
		void OnCompleted(TaskCompletionCallback callback) const;

		// Follows TaskHandle::Wait() rules.
		void Wait() const;

	private:
		void Bind(TaskHandle handle);

		String _name{};
		TaskHandle _handle{};
		bool _bound{};

		friend class TaskGraph;
	};

	class ZNCORE_API TaskGraph final
	{
	public:
		explicit TaskGraph(StringView name = u8"TaskGraph");

		TaskGraph(const TaskGraph&) = delete;
		TaskGraph& operator=(const TaskGraph&) = delete;

		void Reset(StringView name = u8"TaskGraph");

		[[nodiscard]] TaskToken AddTask(const TaskDesc& desc, TaskFunction function);
		[[nodiscard]] TaskHandle Submit(TaskSystem& tasks, TaskGraphEvent* completionEvent = nullptr);

		[[nodiscard]] bool IsEmpty() const noexcept;
		[[nodiscard]] bool IsSubmitted() const noexcept;
		[[nodiscard]] size_t GetTaskCount() const noexcept;

	private:
		struct Node final
		{
			String name{};
			TaskPriority priority{ TaskPriority::Normal };
			TaskExecutionTarget target{ TaskExecutionTarget::Worker };
			TaskFunction function{};
			TArray<uint32_t> prerequisites{};
			TArray<uint32_t> dependents{};
		};

		void AddDependency(uint32_t prerequisite, uint32_t dependent);
		[[nodiscard]] bool HasPath(uint32_t from, uint32_t target) const;

		String _name{};
		TArray<Node> _nodes{};
		bool _submitted{};

		friend class TaskToken;
		friend class TaskSystem;
	};

	class ZNCORE_API TaskGroup final
	{
	public:
		explicit TaskGroup(TaskSystem& tasks) noexcept;
		~TaskGroup();

		TaskGroup(const TaskGroup&) = delete;
		TaskGroup& operator=(const TaskGroup&) = delete;

		// Launches a task owned by this group. The destructor waits for currently registered tasks.
		void Launch(const TaskDesc& desc, TaskFunction function);

		// Adds an externally created task to the current wait set. Invalid handles are ignored.
		void Add(TaskHandle handle);

		// Waits for tasks currently registered in the group. Follows TaskHandle::Wait() rules.
		// 未着手の分は呼び出しスレッドが引き取って実行する(ワーカー上からでも、子は並列に回る)。
		void Wait();

		[[nodiscard]] size_t GetTaskCount() const noexcept;
		[[nodiscard]] bool IsComplete() const noexcept;

	private:
		TaskSystem* _tasks{};
		TArray<TaskHandle> _handles{};
	};

	class ZNCORE_API TaskPipe final
	{
	public:
		explicit TaskPipe(TaskSystem& tasks, const TaskDesc& desc = {});

		TaskPipe(const TaskPipe&) = delete;
		TaskPipe& operator=(const TaskPipe&) = delete;

		// Serializes tasks submitted to the same pipe. Use it to funnel access to a shared resource
		// without manually locking inside every task.
		[[nodiscard]] TaskHandle Launch(const TaskDesc& desc, TaskFunction function);

		// Waits for the pipe tail at the time of the call. Tasks added later are not included.
		void Wait() const;

		[[nodiscard]] bool IsComplete() const noexcept;

	private:
		TaskSystem* _tasks{};
		String _name{};
		mutable std::mutex _mutex{};
		TaskHandle _tail{};
	};

	struct ParallelForDesc final
	{
		StringView debugName{ u8"ParallelFor" };
		size_t count{};
		size_t minBatchSize{ 256 };
	};

	template <typename Function>
	void ParallelFor(TaskSystem& tasks, const ParallelForDesc& desc, Function&& function)
	{
		if (desc.count == 0)
		{
			return;
		}

		const size_t workerCount{ static_cast<size_t>(tasks.GetWorkerCount()) };
		const size_t targetTaskCount{ workerCount > 0 ? workerCount : size_t{ 1 } };
		const size_t minBatchSize{ desc.minBatchSize > 0 ? desc.minBatchSize : size_t{ 1 } };
		size_t batchSize{ (desc.count + targetTaskCount - 1) / targetTaskCount };
		if (batchSize < minBatchSize)
		{
			batchSize = minBatchSize;
		}

		auto runRange = [&function](const size_t begin, const size_t end) mutable
			{
				function(begin, end);
			};

		if (tasks.IsSingleThreaded())
		{
			// 単一スレッドモード(デバッグ)では fork せず inline 実行する。
			// worker 上(ネスト)でも fork する: TaskGroup::Wait が未着手の範囲を呼び出しスレッドで引き取るので並列に回る。
			for (size_t begin{ 0 }; begin < desc.count; begin += batchSize)
			{
				const size_t end{ (begin + batchSize < desc.count) ? begin + batchSize : desc.count };
				runRange(begin, end);
			}
			return;
		}

		TaskGroup group{ tasks };
		// Submit one task per range, not one task per index. The callback owns the inner loop.
		for (size_t begin{ 0 }; begin < desc.count; begin += batchSize)
		{
			const size_t end{ (begin + batchSize < desc.count) ? begin + batchSize : desc.count };
			// ParallelFor waits before returning, so the referenced callable stays alive.
			group.Launch(TaskDesc{ .name = desc.debugName }, [begin, end, functionPtr = std::addressof(function)]() mutable
				{
					(*functionPtr)(begin, end);
				});
		}
		group.Wait();
	}
}
