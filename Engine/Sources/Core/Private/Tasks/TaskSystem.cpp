#include <ZnCore/Tasks/TaskSystem.h>

#include <ZnCore/Tasks/ThreadPool.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace zen
{
	struct TaskHandle::State final
	{
		void MarkComplete()
		{
			{
				std::lock_guard lock{ mutex };
				complete.store(true, std::memory_order::release);
			}
			condition.notify_all();
		}

		std::atomic<bool> complete{ false };
		mutable std::mutex mutex{};
		mutable std::condition_variable condition{};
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
		return !_state || _state->complete.load(std::memory_order::acquire);
	}

	void TaskHandle::Wait() const
	{
		if (!_state)
		{
			return;
		}

		std::unique_lock lock{ _state->mutex };
		_state->condition.wait(lock, [this]
			{
				return _state->complete.load(std::memory_order::acquire);
			});
	}

	class TaskSystem::Impl final
	{
	public:
		explicit Impl(const TaskSystemDesc& desc)
			: _threadPool{ ThreadPoolDesc{ .workerCount = desc.workerCount, .debugName = desc.debugName } }
		{
		}

		[[nodiscard]] TaskHandle Launch(const StringView name, TaskFunction function)
		{
			std::shared_ptr<TaskHandle::State> handleState{ std::make_shared<TaskHandle::State>() };
			std::shared_ptr<TaskItem> task{ std::make_shared<TaskItem>() };
			task->state = handleState;
			task->function = std::move(function);

			TaskHandle handle{ std::move(handleState) };
			_threadPool.Enqueue(name, [task = std::move(task)]() mutable
				{
					task->function();
					task->state->MarkComplete();
				});

			return handle;
		}

		void Shutdown()
		{
			_threadPool.Shutdown();
		}

		[[nodiscard]] uint32_t GetWorkerCount() const noexcept
		{
			return _threadPool.GetWorkerCount();
		}

		[[nodiscard]] bool IsShutdownRequested() const noexcept
		{
			return _threadPool.IsShutdownRequested();
		}

	private:
		struct TaskItem final
		{
			TaskFunction function{};
			std::shared_ptr<TaskHandle::State> state{};
		};

		ThreadPool _threadPool;
	};

	TaskSystem::TaskSystem(const TaskSystemDesc& desc)
		: _impl{ std::make_unique<Impl>(desc) }
	{
	}

	TaskSystem::~TaskSystem() = default;

	TaskHandle TaskSystem::Launch(const StringView name, TaskFunction function)
	{
		return _impl->Launch(name, std::move(function));
	}

	void TaskSystem::Shutdown()
	{
		_impl->Shutdown();
	}

	uint32_t TaskSystem::GetWorkerCount() const noexcept
	{
		return _impl->GetWorkerCount();
	}

	bool TaskSystem::IsShutdownRequested() const noexcept
	{
		return _impl->IsShutdownRequested();
	}

	uint32_t TaskSystem::GetRecommendedWorkerCount() noexcept
	{
		return ThreadPool::GetRecommendedWorkerCount();
	}
}
