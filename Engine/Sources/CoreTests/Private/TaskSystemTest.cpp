#include <ZnCore/Tasks/ThreadPool.h>
#include <ZnCore/BuildConfig.h>
#include <ZnCore/Tasks/TaskSystem.h>

#include <ZnCore/AssertionMacros.h>

#include <cstdint>
#include <cstddef>
#include <gtest/gtest.h>

#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
	std::atomic<int> GCapturedTaskSystemAssertionCount{ 0 };
	std::atomic<int> GCapturedTaskSystemAssertionKind{ 0 };

	zen::AssertionAction CaptureTaskSystemAssertion(const zen::AssertionFailure& failure) noexcept
	{
		GCapturedTaskSystemAssertionKind.store(static_cast<int>(failure.kind), std::memory_order::release);
		GCapturedTaskSystemAssertionCount.fetch_add(1, std::memory_order::acq_rel);
		return zen::AssertionAction::Continue;
	}

	template<typename Predicate>
	[[nodiscard]] bool WaitForCondition(Predicate&& predicate, const std::chrono::milliseconds timeout = std::chrono::milliseconds{ 1000 })
	{
		const auto deadline{ std::chrono::steady_clock::now() + timeout };
		while (!predicate() && std::chrono::steady_clock::now() < deadline)
		{
			std::this_thread::yield();
		}
		return predicate();
	}

	// ワーカーが終えるのを待つ。TaskHandle::Wait() は未着手の相手を呼び出しスレッドで引き取って実行するので、
	// 「ワーカーで走ること」を前提にするテストはこちらで待つ。
	void WaitForWorkers(const zen::TaskHandle& handle)
	{
		ASSERT_TRUE(WaitForCondition([&handle]
			{
				return handle.IsComplete();
			}, std::chrono::seconds{ 10 }));
	}

	class TaskSystemAssertionHandlerScope final
	{
	public:
		TaskSystemAssertionHandlerScope()
			: _previous{ zen::SetAssertionHandler(&CaptureTaskSystemAssertion) }
		{
			GCapturedTaskSystemAssertionCount.store(0, std::memory_order::release);
			GCapturedTaskSystemAssertionKind.store(0, std::memory_order::release);
		}

		~TaskSystemAssertionHandlerScope()
		{
			[[maybe_unused]] const zen::AssertionHandler replaced{ zen::SetAssertionHandler(_previous) };
		}

		TaskSystemAssertionHandlerScope(const TaskSystemAssertionHandlerScope&) = delete;
		TaskSystemAssertionHandlerScope& operator=(const TaskSystemAssertionHandlerScope&) = delete;

	private:
		zen::AssertionHandler _previous{};
	};

	TEST(TaskSystemTest, DefaultConstructedHandleIsComplete)
	{
		const zen::TaskHandle handle{};

		EXPECT_FALSE(handle.IsValid());
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_FALSE(handle.IsCancelled());
		EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Completed);
		handle.Wait();
	}

	TEST(TaskSystemTest, LaunchRunsTaskAndCompletesHandle)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"SetValue" }, [&value]
			{
				value.store(42, std::memory_order::release);
			}) };

		EXPECT_TRUE(handle.IsValid());
		EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Pending);
		handle.Wait();
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_FALSE(handle.IsCancelled());
		EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Completed);
		EXPECT_EQ(value.load(std::memory_order::acquire), 42);
	}

	TEST(TaskSystemTest, CompletedTaskReleasesCapturedObjectsBeforeHandleDies)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::weak_ptr<int> weakCapture{};

		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"CaptureLifetime" }, [capture = std::make_shared<int>(42), &weakCapture]
			{
				weakCapture = capture;
			}) };

		handle.Wait();

		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(weakCapture.expired());
	}

	TEST(TaskSystemTest, MultipleWorkersRunTasksConcurrently)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };

		std::mutex mutex{};
		std::condition_variable condition{};
		int started{ 0 };
		bool releaseTasks{ false };

		const zen::TaskHandle first{ tasks.Launch(zen::TaskDesc{ .name = u8"First" }, [&]
			{
				std::unique_lock lock{ mutex };
				++started;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTasks; });
			}) };

		const zen::TaskHandle second{ tasks.Launch(zen::TaskDesc{ .name = u8"Second" }, [&]
			{
				std::unique_lock lock{ mutex };
				++started;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTasks; });
			}) };

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return started == 2; }));
			releaseTasks = true;
		}
		condition.notify_all();

		first.Wait();
		second.Wait();
		EXPECT_TRUE(first.IsComplete());
		EXPECT_TRUE(second.IsComplete());
	}

	TEST(TaskSystemTest, ShutdownDrainsQueuedTasks)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> completed{ 0 };
		std::vector<zen::TaskHandle> handles{};

		for (int i{ 0 }; i < 16; ++i)
		{
			handles.emplace_back(tasks.Launch(zen::TaskDesc{ .name = u8"Increment" }, [&completed]
				{
					completed.fetch_add(1, std::memory_order::acq_rel);
				}));
		}

		tasks.Shutdown();

		for (const zen::TaskHandle& handle : handles)
		{
			EXPECT_TRUE(handle.IsComplete());
		}
		EXPECT_TRUE(tasks.IsShutdownRequested());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 16);
	}

	TEST(TaskSystemTest, OnCompletedRunsAfterTaskCompletes)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> releaseTask{ false };
		std::atomic<int> callbackCount{ 0 };

		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"BlockedTask" }, [&releaseTask]
			{
				while (!releaseTask.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
			}) };

		handle.OnCompleted([&callbackCount]
			{
				callbackCount.fetch_add(1, std::memory_order::acq_rel);
			});

		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 0);
		releaseTask.store(true, std::memory_order::release);
		handle.Wait();
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, OnCompletedRunsImmediatelyForCompletedHandle)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"CompleteTask" }, []
			{
			}) };
		handle.Wait();

		std::atomic<int> callbackCount{ 0 };
		handle.OnCompleted([&callbackCount]
			{
				callbackCount.fetch_add(1, std::memory_order::acq_rel);
			});

		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, CancelledQueuedNamedThreadTaskDoesNotRun)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> ran{ false };
		std::atomic<int> callbackCount{ 0 };

		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"CancelledBeforePump", .target = zen::TaskExecutionTarget::GameThread },
			[&ran]
			{
				ran.store(true, std::memory_order::release);
			}) };

		handle.OnCompleted([&callbackCount]
			{
				callbackCount.fetch_add(1, std::memory_order::acq_rel);
			});

		EXPECT_TRUE(handle.Cancel());
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(handle.IsCancelled());
		EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Cancelled);
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
		EXPECT_EQ(tasks.GetPendingNamedTaskCount(zen::TaskExecutionTarget::GameThread), 0u);
		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 0u);
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, CancelRunningTaskFailsAndTaskCompletesNormally)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::mutex mutex{};
		std::condition_variable condition{};
		bool started{ false };
		bool releaseTask{ false };

		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"RunningTask" }, [&]
			{
				std::unique_lock lock{ mutex };
				started = true;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTask; });
			}) };

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return started; }));
			EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Running);
			EXPECT_FALSE(handle.Cancel());
			releaseTask = true;
		}
		condition.notify_all();

		handle.Wait();
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_FALSE(handle.IsCancelled());
		EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Completed);
	}

	TEST(TaskSystemTest, WorkerThreadStateIsVisibleInsideLaunchedTask)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> wasWorkerThread{ false };
		std::atomic<uint32_t> workerIndex{ static_cast<uint32_t>(-1) };

		EXPECT_FALSE(zen::TaskSystem::IsWorkerThread());
		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"InspectWorkerThread" }, [&]
			{
				wasWorkerThread.store(zen::TaskSystem::IsWorkerThread(), std::memory_order::release);
				workerIndex.store(zen::TaskSystem::GetCurrentWorkerIndex(), std::memory_order::release);
			}) };

		WaitForWorkers(handle);
		EXPECT_TRUE(wasWorkerThread.load(std::memory_order::acquire));
		EXPECT_EQ(workerIndex.load(std::memory_order::acquire), 0u);
		EXPECT_FALSE(zen::TaskSystem::IsWorkerThread());
	}

	TEST(TaskSystemTest, CompletedHandleWaitFromWorkerDoesNotReportCheck)
	{
		TaskSystemAssertionHandlerScope handlerScope;
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"AlreadyComplete" } };
		ASSERT_TRUE(event.Signal());

		const zen::TaskHandle waiter{ tasks.Launch(zen::TaskDesc{ .name = u8"WaitCompletedHandle" }, [&event]
			{
				event.Wait();
			}) };

		WaitForWorkers(waiter);
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, IncompleteHandleWaitFromWorkerReportsCheck)
	{
		TaskSystemAssertionHandlerScope handlerScope;
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"ExternalSignal" } };

		const zen::TaskHandle waiter{ tasks.Launch(zen::TaskDesc{ .name = u8"WaitIncompleteHandle" }, [&event]
			{
				event.Wait();
			}) };

		ASSERT_TRUE(WaitForCondition([]
			{
				return GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire) != 0;
			}, std::chrono::seconds{ 2 }));

		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);
		EXPECT_EQ(
			GCapturedTaskSystemAssertionKind.load(std::memory_order::acquire),
			static_cast<int>(zen::AssertionKind::Check));

		ASSERT_TRUE(WaitForCondition([&waiter]
			{
				return waiter.IsComplete();
			}, std::chrono::seconds{ 2 }));
		EXPECT_TRUE(waiter.IsComplete());
		EXPECT_FALSE(event.IsSignaled());

		ASSERT_TRUE(event.Signal());
		waiter.Wait();
	}

	TEST(TaskSystemTest, TaskEventSignalsOnlyOnceAndCompletesHandle)
	{
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"IoReady" } };
		const zen::TaskHandle handle{ event.GetHandle() };

		EXPECT_FALSE(event.IsSignaled());
		EXPECT_FALSE(handle.IsComplete());

		EXPECT_TRUE(event.Signal());
		EXPECT_TRUE(event.IsSignaled());
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_FALSE(event.Signal());
		handle.Wait();
	}

	TEST(TaskSystemTest, TaskGroupCanWaitForTaskEventHandle)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"ExternalSignal" } };

		std::atomic<bool> waitFinished{ false };
		const zen::TaskHandle signaler{ tasks.Launch(zen::TaskDesc{ .name = u8"SignalEvent" }, [&event]
			{
				EXPECT_TRUE(event.Signal());
			}) };

		zen::TaskGroup group{ tasks };
		group.Add(event.GetHandle());
		group.Wait();
		signaler.Wait();

		waitFinished.store(true, std::memory_order::release);
		EXPECT_TRUE(waitFinished.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, LaunchAfterWaitsForPrerequisiteEvent)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"IoReady" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.LaunchAfter(zen::TaskDesc{ .name = u8"AfterIoReady" }, event.GetHandle(), [&value]
			{
				value.store(42, std::memory_order::release);
			}) };

		EXPECT_TRUE(handle.IsValid());
		EXPECT_FALSE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 0);

		EXPECT_TRUE(event.Signal());
		handle.Wait();
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 42);
	}

	TEST(TaskSystemTest, LaunchAfterRunsWhenPrerequisiteIsAlreadyComplete)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		const zen::TaskHandle prerequisite{ tasks.Launch(zen::TaskDesc{ .name = u8"Prerequisite" }, []
			{
			}) };
		prerequisite.Wait();

		std::atomic<int> value{ 0 };
		const zen::TaskHandle handle{ tasks.LaunchAfter(zen::TaskDesc{ .name = u8"AlreadyReady" }, prerequisite, [&value]
			{
				value.store(7, std::memory_order::release);
			}) };

		handle.Wait();
		EXPECT_EQ(value.load(std::memory_order::acquire), 7);
	}

	TEST(TaskSystemTest, LaunchAfterIgnoresCompletedPrerequisitesAndWaitsForPendingOnes)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent completed{ zen::TaskDesc{ .name = u8"CompletedPrerequisite" } };
		zen::TaskEvent pending{ zen::TaskDesc{ .name = u8"PendingPrerequisite" } };
		ASSERT_TRUE(completed.Signal());

		const zen::TaskHandle prerequisites[]{ completed.GetHandle(), pending.GetHandle() };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.LaunchAfter(
			zen::TaskDesc{ .name = u8"AfterMixedPrerequisites" },
			zen::Span<const zen::TaskHandle>{ prerequisites, 2 },
			[&value]
			{
				value.store(1, std::memory_order::release);
			}) };

		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_FALSE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 0);

		EXPECT_TRUE(pending.Signal());
		handle.Wait();
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, LaunchAfterWaitsForAllPrerequisites)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent first{ zen::TaskDesc{ .name = u8"FirstReady" } };
		zen::TaskEvent second{ zen::TaskDesc{ .name = u8"SecondReady" } };
		const std::array<zen::TaskHandle, 2> prerequisites{ first.GetHandle(), second.GetHandle() };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.LaunchAfter(
			zen::TaskDesc{ .name = u8"AfterBoth" },
			zen::Span<const zen::TaskHandle>{ prerequisites.data(), prerequisites.size() },
			[&value]
			{
				value.store(99, std::memory_order::release);
			}) };

		EXPECT_TRUE(first.Signal());
		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_FALSE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 0);

		EXPECT_TRUE(second.Signal());
		handle.Wait();
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 99);
	}

	TEST(TaskSystemTest, LaunchAfterWithNoPrerequisitesLaunchesImmediately)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.LaunchAfter(
			zen::TaskDesc{ .name = u8"NoPrerequisites" },
			zen::Span<const zen::TaskHandle>{},
			[&value]
			{
				value.store(11, std::memory_order::release);
			}) };

		handle.Wait();
		EXPECT_EQ(value.load(std::memory_order::acquire), 11);
	}

	TEST(TaskSystemTest, PendingLaunchIsCancelledWhenTaskSystemDiesBeforePrerequisite)
	{
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"ExternalPrerequisite" } };
		zen::TaskHandle dependent{};
		std::atomic<bool> ran{ false };
		std::atomic<int> callbackCount{ 0 };

		{
			zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
			dependent = tasks.LaunchAfter(zen::TaskDesc{ .name = u8"CancelledDependent" }, event.GetHandle(), [&ran]
				{
					ran.store(true, std::memory_order::release);
				});
			dependent.OnCompleted([&callbackCount]
				{
					callbackCount.fetch_add(1, std::memory_order::acq_rel);
				});
			EXPECT_TRUE(dependent.IsValid());
			EXPECT_FALSE(dependent.IsComplete());
			EXPECT_EQ(dependent.GetStatus(), zen::TaskStatus::Pending);
		}

		EXPECT_TRUE(event.Signal());
		dependent.Wait();

		EXPECT_TRUE(dependent.IsComplete());
		EXPECT_TRUE(dependent.IsCancelled());
		EXPECT_EQ(dependent.GetStatus(), zen::TaskStatus::Cancelled);
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, MultiPrerequisitePendingLaunchIsCancelledWhenTaskSystemDiesBeforeAllPrerequisitesComplete)
	{
		zen::TaskEvent first{ zen::TaskDesc{ .name = u8"FirstExternalPrerequisite" } };
		zen::TaskEvent second{ zen::TaskDesc{ .name = u8"SecondExternalPrerequisite" } };
		zen::TaskHandle dependent{};
		std::atomic<bool> ran{ false };
		std::atomic<int> callbackCount{ 0 };

		{
			zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
			const std::array prerequisites{ first.GetHandle(), second.GetHandle() };
			dependent = tasks.LaunchAfter(
				zen::TaskDesc{ .name = u8"CancelledMultiDependent" },
				zen::Span<const zen::TaskHandle>{ prerequisites.data(), prerequisites.size() },
				[&ran]
				{
					ran.store(true, std::memory_order::release);
				});
			dependent.OnCompleted([&callbackCount]
				{
					callbackCount.fetch_add(1, std::memory_order::acq_rel);
				});
			EXPECT_TRUE(dependent.IsValid());
			EXPECT_FALSE(dependent.IsComplete());
			EXPECT_EQ(dependent.GetStatus(), zen::TaskStatus::Pending);

			EXPECT_TRUE(first.Signal());
			EXPECT_FALSE(dependent.IsComplete());
		}

		EXPECT_TRUE(second.Signal());
		dependent.Wait();

		EXPECT_TRUE(dependent.IsComplete());
		EXPECT_TRUE(dependent.IsCancelled());
		EXPECT_EQ(dependent.GetStatus(), zen::TaskStatus::Cancelled);
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, LaunchTaskReturnsResult)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };

		zen::TTask<int> task{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"ReturnInt" }, []
			{
				return 42;
			}) };

		EXPECT_TRUE(task.IsValid());
		EXPECT_EQ(task.GetResult(), 42);
		EXPECT_TRUE(task.IsComplete());
	}

	TEST(TaskSystemTest, LaunchTaskHandleCanBeUsedAsPrerequisite)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TTask<int> first{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"ComputeValue" }, []
			{
				return 7;
			}) };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle second{ tasks.LaunchAfter(zen::TaskDesc{ .name = u8"UseValue" }, first.GetHandle(), [&]
			{
				value.store(first.GetResult() + 1, std::memory_order::release);
			}) };

		second.Wait();
		EXPECT_EQ(value.load(std::memory_order::acquire), 8);
	}

	TEST(TaskSystemTest, LaunchTaskSupportsMoveOnlyResult)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };

		zen::TTask<std::unique_ptr<int>> task{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"ReturnUniquePtr" }, []
			{
				return std::make_unique<int>(123);
			}) };

		std::unique_ptr<int>& result{ task.GetResult() };
		ASSERT_NE(result, nullptr);
		EXPECT_EQ(*result, 123);
	}

	TEST(TaskSystemTest, TryGetResultReturnsNullUntilTaskCompletes)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };

		std::mutex mutex{};
		std::condition_variable condition{};
		bool started{ false };
		bool releaseTask{ false };

		zen::TTask<int> task{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"DelayedValue" }, [&]
			{
				std::unique_lock lock{ mutex };
				started = true;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTask; });
				return 42;
			}) };

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return started; }));
		}

		EXPECT_EQ(task.TryGetResult(), nullptr);

		{
			std::scoped_lock lock{ mutex };
			releaseTask = true;
		}
		condition.notify_all();

		task.Wait();
		int* result{ task.TryGetResult() };
		ASSERT_NE(result, nullptr);
		EXPECT_EQ(*result, 42);
	}

	TEST(TaskSystemTest, TryGetResultFromWorkerDoesNotBlockIncompleteTask)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };

		std::atomic<bool> returnedNull{ false };
		std::atomic<bool> childRan{ false };

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"Parent" }, [&]
			{
				zen::TTask<int> child{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"ChildValue" }, [&]
					{
						childRan.store(true, std::memory_order::release);
						return 7;
					}) };

				returnedNull.store(child.TryGetResult() == nullptr, std::memory_order::release);
			}) };

		WaitForWorkers(parent); // 親を呼び出しスレッドに引き取らせない(唯一のワーカーが親で塞がっている間、子は走れない)
		tasks.Shutdown();

		EXPECT_TRUE(returnedNull.load(std::memory_order::acquire));
		EXPECT_TRUE(childRan.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, WhenAllThenRunsAfterEveryPrerequisite)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent first{ zen::TaskDesc{ .name = u8"FirstReady" } };
		zen::TaskEvent second{ zen::TaskDesc{ .name = u8"SecondReady" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle continuation{ zen::WhenAll({ first.GetHandle(), second.GetHandle() }).Then(
			tasks,
			zen::TaskDesc{ .name = u8"AfterWhenAll" },
			[&value]
			{
				value.store(1, std::memory_order::release);
			}) };

		EXPECT_EQ(zen::WhenAll({ first.GetHandle(), second.GetHandle() }).GetPrerequisiteCount(), 2u);
		EXPECT_TRUE(first.Signal());
		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_FALSE(continuation.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 0);

		EXPECT_TRUE(second.Signal());
		continuation.Wait();

		EXPECT_TRUE(continuation.IsComplete());
		EXPECT_EQ(continuation.GetStatus(), zen::TaskStatus::Completed);
		EXPECT_EQ(value.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, WhenAllThenTaskReturnsValueAfterInputsComplete)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TTask<int> first{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"FirstValue" }, []
			{
				return 20;
			}) };
		zen::TTask<int> second{ tasks.LaunchTask(zen::TaskDesc{ .name = u8"SecondValue" }, []
			{
				return 22;
			}) };

		const std::array<zen::TaskHandle, 2> prerequisites{ first.GetHandle(), second.GetHandle() };
		zen::TTask<int> sum{ zen::WhenAll(zen::Span<const zen::TaskHandle>{ prerequisites.data(), prerequisites.size() }).ThenTask(
			tasks,
			zen::TaskDesc{ .name = u8"SumValues" },
			[&first, &second]
			{
				return first.GetResult() + second.GetResult();
			}) };

		EXPECT_EQ(sum.GetResult(), 42);
		EXPECT_FALSE(sum.IsCancelled());
	}

	TEST(TaskSystemTest, CancelledThenTaskDoesNotProduceResult)
	{
		zen::TaskEvent prerequisite{ zen::TaskDesc{ .name = u8"ExternalPrerequisite" } };
		zen::TTask<int> continuation{};
		std::atomic<bool> ran{ false };

		{
			zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
			continuation = zen::WhenAll(prerequisite.GetHandle()).ThenTask(
				tasks,
				zen::TaskDesc{ .name = u8"CancelledThenTask" },
				[&ran]
				{
					ran.store(true, std::memory_order::release);
					return 123;
				});

			EXPECT_TRUE(continuation.IsValid());
			EXPECT_FALSE(continuation.IsComplete());
			EXPECT_EQ(continuation.TryGetResult(), nullptr);
		}

		EXPECT_TRUE(prerequisite.Signal());
		continuation.Wait();

		EXPECT_TRUE(continuation.IsComplete());
		EXPECT_TRUE(continuation.IsCancelled());
		EXPECT_EQ(continuation.GetStatus(), zen::TaskStatus::Cancelled);
		EXPECT_EQ(continuation.TryGetResult(), nullptr);
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, EmptyWhenAllThenRunsImmediately)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle continuation{ zen::WhenAll(zen::Span<const zen::TaskHandle>{}).Then(
			tasks,
			zen::TaskDesc{ .name = u8"EmptyWhenAll" },
			[&value]
			{
				value.store(1, std::memory_order::release);
			}) };

		continuation.Wait();
		EXPECT_TRUE(continuation.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, HigherPriorityQueuedTasksRunFirst)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };

		std::mutex mutex{};
		std::condition_variable condition{};
		bool blockerStarted{ false };
		bool releaseBlocker{ false };
		std::vector<int> order{};

		const zen::TaskHandle blocker{ tasks.Launch(zen::TaskDesc{ .name = u8"Blocker" }, [&]
			{
				std::unique_lock lock{ mutex };
				blockerStarted = true;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseBlocker; });
			}) };

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return blockerStarted; }));
		}

		const zen::TaskHandle normal{ tasks.Launch(
			zen::TaskDesc{ .name = u8"Normal", .priority = zen::TaskPriority::Normal },
			[&]
			{
				std::lock_guard lock{ mutex };
				order.push_back(1);
			}) };
		const zen::TaskHandle high{ tasks.Launch(
			zen::TaskDesc{ .name = u8"High", .priority = zen::TaskPriority::High },
			[&]
			{
				std::lock_guard lock{ mutex };
				order.push_back(2);
			}) };

		{
			std::lock_guard lock{ mutex };
			releaseBlocker = true;
		}
		condition.notify_all();

		// 実行順を見るテストなので、呼び出しスレッドに引き取らせない(Wait() だと Normal を先に実行しうる)。
		WaitForWorkers(blocker);
		WaitForWorkers(normal);
		WaitForWorkers(high);

		ASSERT_EQ(order.size(), 2u);
		EXPECT_EQ(order[0], 2);
		EXPECT_EQ(order[1], 1);
	}

	TEST(TaskSystemTest, NamedThreadTaskRunsOnlyWhenPumped)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"GameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&value]
			{
				EXPECT_FALSE(zen::TaskSystem::IsWorkerThread());
				value.store(1, std::memory_order::release);
			}) };

		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_FALSE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 0);

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, NamedThreadPumpHonorsMaxTasks)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> completed{ 0 };

		const zen::TaskHandle first{ tasks.Launch(
			zen::TaskDesc{ .name = u8"FirstGameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };
		const zen::TaskHandle second{ tasks.Launch(
			zen::TaskDesc{ .name = u8"SecondGameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread, 1), 1u);
		EXPECT_EQ(completed.load(std::memory_order::acquire), 1);
		EXPECT_NE(first.IsComplete(), second.IsComplete());

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
		EXPECT_TRUE(first.IsComplete());
		EXPECT_TRUE(second.IsComplete());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 2);
	}

	TEST(TaskSystemTest, NamedThreadPumpExposesCurrentTargetAndPendingCount)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> observedPumpState{ false };

		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"InspectNamedPump", .target = zen::TaskExecutionTarget::RenderThread },
			[&observedPumpState]
			{
				observedPumpState.store(
					zen::TaskSystem::IsPumpingNamedThread()
					&& zen::TaskSystem::GetCurrentNamedThreadTarget() == zen::TaskExecutionTarget::RenderThread,
					std::memory_order::release);
			}) };

		EXPECT_TRUE(tasks.HasPendingNamedTasks(zen::TaskExecutionTarget::RenderThread));
		EXPECT_EQ(tasks.GetPendingNamedTaskCount(zen::TaskExecutionTarget::RenderThread), 1u);
		EXPECT_EQ(tasks.GetPendingNamedTaskCount(zen::TaskExecutionTarget::Worker), 0u);
		EXPECT_FALSE(zen::TaskSystem::IsPumpingNamedThread());
		EXPECT_EQ(zen::TaskSystem::GetCurrentNamedThreadTarget(), zen::TaskExecutionTarget::Count);

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::RenderThread), 1u);
		EXPECT_FALSE(tasks.HasPendingNamedTasks(zen::TaskExecutionTarget::RenderThread));
		EXPECT_EQ(tasks.GetPendingNamedTaskCount(zen::TaskExecutionTarget::RenderThread), 0u);
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(observedPumpState.load(std::memory_order::acquire));
		EXPECT_FALSE(zen::TaskSystem::IsPumpingNamedThread());
		EXPECT_EQ(zen::TaskSystem::GetCurrentNamedThreadTarget(), zen::TaskExecutionTarget::Count);
	}

	TEST(TaskSystemTest, PumpAllNamedThreadsRunsPumpableTargets)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> completed{ 0 };

		const zen::TaskHandle game{ tasks.Launch(
			zen::TaskDesc{ .name = u8"GameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };
		const zen::TaskHandle render{ tasks.Launch(
			zen::TaskDesc{ .name = u8"RenderThreadTask", .target = zen::TaskExecutionTarget::RenderThread },
			[&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };

		EXPECT_EQ(tasks.PumpAllNamedThreads(1), 2u);
		EXPECT_TRUE(game.IsComplete());
		EXPECT_TRUE(render.IsComplete());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 2);
	}

	TEST(TaskSystemTest, RegisteredNamedThreadRejectsPumpFromOtherThread)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> ran{ false };

		tasks.RegisterNamedThread(zen::TaskExecutionTarget::GameThread);
		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"OwnedGameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&ran]
			{
				ran.store(true, std::memory_order::release);
			}) };

		std::thread otherThread{ [&tasks]
			{
				EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 0u);
			} };
		otherThread.join();

		EXPECT_FALSE(handle.IsComplete());
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);
		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(ran.load(std::memory_order::acquire));
		tasks.UnregisterNamedThread(zen::TaskExecutionTarget::GameThread);
	}

	TEST(TaskSystemTest, ScopedNamedThreadUnregistersOnDestruction)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };

		{
			zen::ScopedNamedThread scope{ tasks, zen::TaskExecutionTarget::GameThread };
			std::thread otherThread{ [&tasks]
				{
					EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 0u);
				} };
			otherThread.join();
		}

		std::atomic<bool> ran{ false };
		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"AfterScopedOwner", .target = zen::TaskExecutionTarget::GameThread },
			[&ran]
			{
				ran.store(true, std::memory_order::release);
			}) };

		std::thread otherThread{ [&tasks]
			{
				EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
			} };
		otherThread.join();

		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(ran.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, WaitingIncompleteNamedThreadTaskReportsCheckAndDoesNotBlock)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> ran{ false };

		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"NamedWaitTarget", .target = zen::TaskExecutionTarget::GameThread },
			[&ran]
			{
				ran.store(true, std::memory_order::release);
			}) };

		handle.Wait();

		EXPECT_FALSE(handle.IsComplete());
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(ran.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, NamedThreadQueuedTasksAreCancelledOnShutdown)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> ran{ false };

		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"NeverPumpedGameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&ran]
			{
				ran.store(true, std::memory_order::release);
			}) };

		tasks.Shutdown();

		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(handle.IsCancelled());
		EXPECT_EQ(handle.GetStatus(), zen::TaskStatus::Cancelled);
		EXPECT_FALSE(ran.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, WorkerWaitForNamedThreadTaskReportsCheckAndDoesNotRunIt)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskHandle namedHandle{};
		std::atomic<bool> namedRan{ false };

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"WorkerParent" }, [&]
			{
				namedHandle = tasks.Launch(
					zen::TaskDesc{ .name = u8"NamedChild", .target = zen::TaskExecutionTarget::GameThread },
					[&namedRan]
					{
						namedRan.store(true, std::memory_order::release);
					});
				namedHandle.Wait();
			}) };

		WaitForWorkers(parent);
		EXPECT_TRUE(parent.IsComplete());
		EXPECT_FALSE(namedRan.load(std::memory_order::acquire));
		EXPECT_FALSE(namedHandle.IsComplete());
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
		EXPECT_TRUE(namedHandle.IsComplete());
		EXPECT_TRUE(namedRan.load(std::memory_order::acquire));
	}

	TEST(TaskSystemTest, WaitDuringNamedThreadPumpReportsCheckAndDoesNotBlock)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"ExternalEvent" } };
		std::atomic<bool> waitReturned{ false };

		const zen::TaskHandle handle{ tasks.Launch(
			zen::TaskDesc{ .name = u8"WaitingGameThreadTask", .target = zen::TaskExecutionTarget::GameThread },
			[&]
			{
				event.Wait();
				waitReturned.store(true, std::memory_order::release);
			}) };

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);

		EXPECT_TRUE(handle.IsComplete());
		EXPECT_TRUE(waitReturned.load(std::memory_order::acquire));
		EXPECT_FALSE(event.IsSignaled());
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskGraphPreservesNamedThreadTaskTarget)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"NamedGraph" };
		std::atomic<int> value{ 0 };

		[[maybe_unused]] const zen::TaskToken task{ graph.AddTask(
			zen::TaskDesc{ .name = u8"NamedGraphTask", .target = zen::TaskExecutionTarget::GameThread },
			[&value]
			{
				EXPECT_FALSE(zen::TaskSystem::IsWorkerThread());
				value.store(1, std::memory_order::release);
			}) };

		const zen::TaskHandle done{ graph.Submit(tasks) };
		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_FALSE(done.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 0);

		EXPECT_EQ(tasks.Pump(zen::TaskExecutionTarget::GameThread), 1u);
		done.Wait();
		EXPECT_TRUE(done.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, EmptyTaskGraphCompletesImmediately)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"EmptyGraph" };

		const zen::TaskHandle done{ graph.Submit(tasks) };

		EXPECT_TRUE(done.IsValid());
		EXPECT_TRUE(done.IsComplete());
		done.Wait();
		EXPECT_TRUE(graph.IsSubmitted());
	}

	TEST(TaskSystemTest, EmptyTaskGraphSignalsCompletionEventImmediately)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"EmptyGraph" };
		zen::TaskGraphEvent event{ u8"EmptyGraphDone" };

		EXPECT_FALSE(event.IsValid());
		const zen::TaskHandle done{ graph.Submit(tasks, &event) };

		EXPECT_TRUE(event.IsValid());
		EXPECT_TRUE(event.IsSignaled());
		EXPECT_TRUE(done.IsComplete());
		EXPECT_TRUE(event.GetHandle().IsComplete());
	}

	TEST(TaskSystemTest, TaskGraphCompletionEventWaitsForSubmittedGraph)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"BlockedGraph" };
		zen::TaskGraphEvent event{ u8"BlockedGraphDone" };

		std::mutex mutex{};
		std::condition_variable condition{};
		bool taskStarted{ false };
		bool releaseTask{ false };
		std::atomic<int> completed{ 0 };

		[[maybe_unused]] const zen::TaskToken blockedTask{ graph.AddTask(zen::TaskDesc{ .name = u8"BlockedTask" }, [&]
			{
				std::unique_lock lock{ mutex };
				taskStarted = true;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTask; });
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };

		const zen::TaskHandle done{ tasks.Submit(graph, &event) };
		EXPECT_TRUE(event.IsValid());
		EXPECT_FALSE(event.IsSignaled());

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return taskStarted; }));
			EXPECT_FALSE(done.IsComplete());
			releaseTask = true;
		}
		condition.notify_all();

		event.Wait();
		EXPECT_TRUE(done.IsComplete());
		EXPECT_TRUE(event.IsSignaled());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskGraphCompletionEventWaitFromWorkerWaitsForRunningTask)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"BlockedGraph" };
		zen::TaskGraphEvent event{ u8"BlockedGraphDone" };

		std::mutex mutex{};
		std::condition_variable condition{};
		bool taskStarted{ false };
		bool releaseTask{ false };
		std::atomic<bool> waitReturned{ false };

		[[maybe_unused]] const zen::TaskToken blockedTask{ graph.AddTask(zen::TaskDesc{ .name = u8"BlockedTask" }, [&]
			{
				std::unique_lock lock{ mutex };
				taskStarted = true;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTask; });
			}) };

		const zen::TaskHandle done{ tasks.Submit(graph, &event) };
		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return taskStarted; }));
		}
		EXPECT_FALSE(done.IsComplete());
		EXPECT_FALSE(event.IsSignaled());

		const zen::TaskHandle waiter{ tasks.Launch(zen::TaskDesc{ .name = u8"GraphEventWaitFromWorker" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());
				event.Wait();
				waitReturned.store(true, std::memory_order::release);
			}) };

		// 相手は別のワーカーが実行中 = 引き取れない。待つ側のワーカーは完了まで待つ(CHECK は出さない)。
		std::this_thread::sleep_for(std::chrono::milliseconds{ 20 });
		EXPECT_FALSE(waitReturned.load(std::memory_order::acquire));
		EXPECT_FALSE(waiter.IsComplete());
		EXPECT_FALSE(done.IsComplete());
		EXPECT_FALSE(event.IsSignaled());

		{
			std::scoped_lock lock{ mutex };
			releaseTask = true;
		}
		condition.notify_all();
		WaitForWorkers(waiter);

		EXPECT_TRUE(waitReturned.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
		EXPECT_TRUE(done.IsComplete());
		EXPECT_TRUE(event.IsSignaled());
	}

	TEST(TaskSystemTest, TaskGraphCompletionEventRunsCallback)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"CallbackGraph" };
		zen::TaskGraphEvent event{ u8"CallbackGraphDone" };
		std::atomic<int> callbackCount{ 0 };

		[[maybe_unused]] const zen::TaskToken work{ graph.AddTask(zen::TaskDesc{ .name = u8"Work" }, []
			{
			}) };

		[[maybe_unused]] const zen::TaskHandle done{ graph.Submit(tasks, &event) };
		event.OnCompleted([&callbackCount]
			{
				callbackCount.fetch_add(1, std::memory_order::acq_rel);
			});

		event.Wait();
		ASSERT_TRUE(WaitForCondition([&callbackCount]
			{
				return callbackCount.load(std::memory_order::acquire) == 1;
			}, std::chrono::seconds{ 2 }));
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskGraphCompletionEventCallbackWaitsForSingleLeafTask)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"SingleLeafCallbackGraph" };
		zen::TaskGraphEvent event{ u8"SingleLeafCallbackGraphDone" };

		std::atomic<bool> releaseLeaf{ false };
		std::atomic<int> stage{ 0 };
		std::atomic<int> callbackCount{ 0 };

		zen::TaskToken root{ graph.AddTask(zen::TaskDesc{ .name = u8"Root" }, [&stage]
			{
				stage.store(1, std::memory_order::release);
			}) };
		zen::TaskToken leaf{ graph.AddTask(zen::TaskDesc{ .name = u8"Leaf" }, [&]
			{
				while (!releaseLeaf.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
				stage.store(2, std::memory_order::release);
			}) };
		root.Precedes(leaf);

		[[maybe_unused]] const zen::TaskHandle done{ tasks.Submit(graph, &event) };
		event.OnCompleted([&callbackCount]
			{
				callbackCount.fetch_add(1, std::memory_order::acq_rel);
			});

		ASSERT_TRUE(WaitForCondition([&stage]
			{
				return stage.load(std::memory_order::acquire) == 1;
			}));
		ASSERT_EQ(stage.load(std::memory_order::acquire), 1);
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 0);
		EXPECT_FALSE(event.IsSignaled());

		releaseLeaf.store(true, std::memory_order::release);
		event.Wait();
		EXPECT_EQ(stage.load(std::memory_order::acquire), 2);

		ASSERT_TRUE(WaitForCondition([&callbackCount]
			{
				return callbackCount.load(std::memory_order::acquire) == 1;
			}));
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskGraphCompletionEventCallbackWaitsForEveryLeafTask)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 3, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"MultiLeafCallbackGraph" };
		zen::TaskGraphEvent event{ u8"MultiLeafCallbackGraphDone" };

		std::atomic<bool> releaseLeft{ false };
		std::atomic<bool> releaseRight{ false };
		std::atomic<int> leafStarted{ 0 };
		std::atomic<int> callbackCount{ 0 };

		zen::TaskToken root{ graph.AddTask(zen::TaskDesc{ .name = u8"Root" }, []
			{
			}) };
		zen::TaskToken left{ graph.AddTask(zen::TaskDesc{ .name = u8"Left" }, [&]
			{
				leafStarted.fetch_add(1, std::memory_order::acq_rel);
				while (!releaseLeft.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
			}) };
		zen::TaskToken right{ graph.AddTask(zen::TaskDesc{ .name = u8"Right" }, [&]
			{
				leafStarted.fetch_add(1, std::memory_order::acq_rel);
				while (!releaseRight.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
			}) };
		root.Precedes(left, right);

		[[maybe_unused]] const zen::TaskHandle done{ tasks.Submit(graph, &event) };
		event.OnCompleted([&callbackCount]
			{
				callbackCount.fetch_add(1, std::memory_order::acq_rel);
			});

		ASSERT_TRUE(WaitForCondition([&leafStarted]
			{
				return leafStarted.load(std::memory_order::acquire) == 2;
			}));
		ASSERT_EQ(leafStarted.load(std::memory_order::acquire), 2);

		releaseLeft.store(true, std::memory_order::release);
		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 0);
		EXPECT_FALSE(event.IsSignaled());

		releaseRight.store(true, std::memory_order::release);
		event.Wait();

		ASSERT_TRUE(WaitForCondition([&callbackCount]
			{
				return callbackCount.load(std::memory_order::acquire) == 1;
			}));
		EXPECT_EQ(callbackCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskGraphRunsDependenciesBeforeDependents)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"DependencyGraph" };

		std::atomic<int> stage{ 0 };

		zen::TaskToken dependent{ graph.AddTask(zen::TaskDesc{ .name = u8"Dependent" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 1);
				stage.store(2, std::memory_order::release);
			}) };

		zen::TaskToken prerequisite{ graph.AddTask(zen::TaskDesc{ .name = u8"Prerequisite" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 0);
				stage.store(1, std::memory_order::release);
			}) };

		dependent.Follows(prerequisite);

		const zen::TaskHandle done{ graph.Submit(tasks) };
		done.Wait();
		EXPECT_EQ(stage.load(std::memory_order::acquire), 2);
	}

	TEST(TaskSystemTest, TaskGraphSubmitsDeepDependencyChainWithoutRecursion)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"DeepDependencyGraph" };
		constexpr int TaskCount{ 1024 };
		std::vector<zen::TaskToken> tokens{};
		tokens.reserve(TaskCount);
		std::atomic<int> stage{ 0 };

		for (int i{ 0 }; i < TaskCount; ++i)
		{
			tokens.push_back(graph.AddTask(zen::TaskDesc{ .name = u8"ChainTask" }, [&stage, i]
				{
					EXPECT_EQ(stage.load(std::memory_order::acquire), i);
					stage.store(i + 1, std::memory_order::release);
				}));
		}
		for (int i{ 1 }; i < TaskCount; ++i)
		{
			tokens[static_cast<size_t>(i)].Follows(tokens[static_cast<size_t>(i - 1)]);
		}

		const zen::TaskHandle done{ graph.Submit(tasks) };
		done.Wait();

		EXPECT_TRUE(done.IsComplete());
		EXPECT_EQ(stage.load(std::memory_order::acquire), TaskCount);
	}

	TEST(TaskSystemTest, TaskGraphIgnoresDuplicateDependencies)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"DuplicateDependencyGraph" };
		std::atomic<int> stage{ 0 };

		zen::TaskToken first{ graph.AddTask(zen::TaskDesc{ .name = u8"First" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 0);
				stage.store(1, std::memory_order::release);
			}) };
		zen::TaskToken second{ graph.AddTask(zen::TaskDesc{ .name = u8"Second" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 1);
				stage.store(2, std::memory_order::release);
			}) };

		second.Follows(first);
		second.Follows(first);

		const zen::TaskHandle done{ graph.Submit(tasks) };
		done.Wait();

		EXPECT_TRUE(done.IsComplete());
		EXPECT_EQ(stage.load(std::memory_order::acquire), 2);
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, TaskGraphWaitsForAllPrerequisites)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 3, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"DiamondGraph" };

		std::atomic<bool> releaseFirst{ false };
		std::atomic<int> prerequisiteCount{ 0 };
		std::atomic<int> dependentCount{ 0 };

		zen::TaskToken first{ graph.AddTask(zen::TaskDesc{ .name = u8"First" }, [&]
			{
				while (!releaseFirst.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
				prerequisiteCount.fetch_add(1, std::memory_order::acq_rel);
			}) };
		zen::TaskToken second{ graph.AddTask(zen::TaskDesc{ .name = u8"Second" }, [&]
			{
				prerequisiteCount.fetch_add(1, std::memory_order::acq_rel);
			}) };
		zen::TaskToken dependent{ graph.AddTask(zen::TaskDesc{ .name = u8"Dependent" }, [&]
			{
				EXPECT_EQ(prerequisiteCount.load(std::memory_order::acquire), 2);
				dependentCount.fetch_add(1, std::memory_order::acq_rel);
			}) };

		first.Precedes(dependent);
		second.Precedes(dependent);

		const zen::TaskHandle done{ tasks.Submit(graph) };
		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_EQ(dependentCount.load(std::memory_order::acquire), 0);

		releaseFirst.store(true, std::memory_order::release);
		done.Wait();
		EXPECT_EQ(dependentCount.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskGraphCompletionHandleWaitsForAllLeafTasks)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 4, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"LeafGraph" };

		std::atomic<int> completed{ 0 };

		zen::TaskToken root{ graph.AddTask(zen::TaskDesc{ .name = u8"Root" }, [&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };
		zen::TaskToken left{ graph.AddTask(zen::TaskDesc{ .name = u8"Left" }, [&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };
		zen::TaskToken right{ graph.AddTask(zen::TaskDesc{ .name = u8"Right" }, [&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };

		root.Precedes(left, right);

		const zen::TaskHandle done{ graph.Submit(tasks) };
		done.Wait();

		EXPECT_TRUE(done.IsComplete());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 3);
	}

	TEST(TaskSystemTest, TaskGraphCompletionHandleWaitsForSingleLeafTask)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"SingleLeafGraph" };

		std::atomic<bool> releaseLeaf{ false };
		std::atomic<int> stage{ 0 };

		zen::TaskToken root{ graph.AddTask(zen::TaskDesc{ .name = u8"Root" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 0);
				stage.store(1, std::memory_order::release);
			}) };
		zen::TaskToken leaf{ graph.AddTask(zen::TaskDesc{ .name = u8"Leaf" }, [&]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 1);
				while (!releaseLeaf.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
				stage.store(2, std::memory_order::release);
			}) };
		root.Precedes(leaf);

		const zen::TaskHandle done{ graph.Submit(tasks) };
		ASSERT_TRUE(WaitForCondition([&stage]
			{
				return stage.load(std::memory_order::acquire) == 1;
			}));
		ASSERT_EQ(stage.load(std::memory_order::acquire), 1);
		EXPECT_FALSE(done.IsComplete());

		releaseLeaf.store(true, std::memory_order::release);
		done.Wait();

		EXPECT_TRUE(done.IsComplete());
		EXPECT_EQ(stage.load(std::memory_order::acquire), 2);
	}

#if ZEN_ENABLE_ASSERT
	TEST(TaskSystemTest, TaskGraphRejectsCycleAndKeepsExistingDependenciesUsable)
	{
		TaskSystemAssertionHandlerScope handlerScope;
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"CycleRejectedGraph" };
		std::atomic<int> stage{ 0 };

		zen::TaskToken first{ graph.AddTask(zen::TaskDesc{ .name = u8"First" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 0);
				stage.store(1, std::memory_order::release);
			}) };
		zen::TaskToken second{ graph.AddTask(zen::TaskDesc{ .name = u8"Second" }, [&stage]
			{
				EXPECT_EQ(stage.load(std::memory_order::acquire), 1);
				stage.store(2, std::memory_order::release);
			}) };

		first.Precedes(second);
		second.Precedes(first);

		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);
		EXPECT_EQ(
			GCapturedTaskSystemAssertionKind.load(std::memory_order::acquire),
			static_cast<int>(zen::AssertionKind::Verify));

		const zen::TaskHandle done{ graph.Submit(tasks) };
		done.Wait();
		EXPECT_EQ(stage.load(std::memory_order::acquire), 2);
	}

	TEST(TaskSystemTest, SubmittedTaskGraphRejectsFurtherMutation)
	{
		TaskSystemAssertionHandlerScope handlerScope;
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGraph graph{ u8"SubmittedGraph" };
		std::atomic<int> completed{ 0 };

		[[maybe_unused]] const zen::TaskToken task{ graph.AddTask(zen::TaskDesc{ .name = u8"Work" }, [&completed]
			{
				completed.fetch_add(1, std::memory_order::acq_rel);
			}) };

		const zen::TaskHandle done{ graph.Submit(tasks) };
		done.Wait();

		const zen::TaskToken rejectedToken{ graph.AddTask(zen::TaskDesc{ .name = u8"Rejected" }, []
			{
			}) };
		graph.Reset(u8"RejectedReset");
		const zen::TaskHandle rejectedSubmit{ graph.Submit(tasks) };

		EXPECT_FALSE(rejectedToken.IsValid());
		EXPECT_FALSE(rejectedSubmit.IsValid());
		EXPECT_TRUE(graph.IsSubmitted());
		EXPECT_EQ(graph.GetTaskCount(), 1u);
		EXPECT_EQ(completed.load(std::memory_order::acquire), 1);
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 3);
		EXPECT_EQ(
			GCapturedTaskSystemAssertionKind.load(std::memory_order::acquire),
			static_cast<int>(zen::AssertionKind::Verify));
	}
#endif

	TEST(TaskSystemTest, TaskPipeRunsTasksInLaunchOrder)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskPipe pipe{ tasks, zen::TaskDesc{ .name = u8"SerialResource" } };

		std::mutex mutex{};
		std::vector<int> order{};
		std::atomic<bool> releaseFirst{ false };

		const zen::TaskHandle first{ pipe.Launch(zen::TaskDesc{ .name = u8"FirstPipeTask" }, [&]
			{
				while (!releaseFirst.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
				std::lock_guard lock{ mutex };
				order.push_back(1);
			}) };

		const zen::TaskHandle second{ pipe.Launch(zen::TaskDesc{ .name = u8"SecondPipeTask" }, [&]
			{
				std::lock_guard lock{ mutex };
				order.push_back(2);
			}) };

		std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		EXPECT_FALSE(second.IsComplete());

		releaseFirst.store(true, std::memory_order::release);
		first.Wait();
		second.Wait();

		ASSERT_EQ(order.size(), 2u);
		EXPECT_EQ(order[0], 1);
		EXPECT_EQ(order[1], 2);
	}

	TEST(TaskSystemTest, TaskPipeDoesNotRunTasksConcurrently)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 4, .debugName = u8"TaskSystemTest" } };
		zen::TaskPipe pipe{ tasks, zen::TaskDesc{ .name = u8"SerialResource" } };
		std::atomic<int> active{ 0 };
		std::atomic<int> maxActive{ 0 };
		std::atomic<int> completed{ 0 };

		for (int i{ 0 }; i < 16; ++i)
		{
			[[maybe_unused]] const zen::TaskHandle handle{ pipe.Launch(zen::TaskDesc{ .name = u8"PipeTask" }, [&]
				{
					const int currentActive{ active.fetch_add(1, std::memory_order::acq_rel) + 1 };
					int observedMax{ maxActive.load(std::memory_order::acquire) };
					while (observedMax < currentActive
						&& !maxActive.compare_exchange_weak(observedMax, currentActive, std::memory_order::acq_rel))
					{
					}

					std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
					active.fetch_sub(1, std::memory_order::acq_rel);
					completed.fetch_add(1, std::memory_order::acq_rel);
				}) };
		}

		pipe.Wait();
		EXPECT_TRUE(pipe.IsComplete());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 16);
		EXPECT_EQ(maxActive.load(std::memory_order::acquire), 1);
	}

	TEST(TaskSystemTest, TaskPipeWaitOnlyWaitsForCurrentTail)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskPipe pipe{ tasks, zen::TaskDesc{ .name = u8"SerialResource" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle first{ pipe.Launch(zen::TaskDesc{ .name = u8"FirstPipeTask" }, [&value]
			{
				value.store(1, std::memory_order::release);
			}) };

		pipe.Wait();
		EXPECT_TRUE(first.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 1);

		const zen::TaskHandle second{ pipe.Launch(zen::TaskDesc{ .name = u8"SecondPipeTask" }, [&value]
			{
				value.store(2, std::memory_order::release);
			}) };
		second.Wait();
		EXPECT_EQ(value.load(std::memory_order::acquire), 2);
	}

	TEST(TaskSystemTest, TaskPipeWaitFromWorkerWaitsForRunningTask)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		zen::TaskPipe pipe{ tasks, zen::TaskDesc{ .name = u8"BlockedPipe" } };

		std::mutex mutex{};
		std::condition_variable condition{};
		bool pipeTaskStarted{ false };
		bool releasePipeTask{ false };
		std::atomic<bool> waitReturned{ false };

		const zen::TaskHandle pipeTask{ pipe.Launch(zen::TaskDesc{ .name = u8"BlockedPipeTask" }, [&]
			{
				std::unique_lock lock{ mutex };
				pipeTaskStarted = true;
				condition.notify_all();
				condition.wait(lock, [&] { return releasePipeTask; });
			}) };

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return pipeTaskStarted; }));
		}

		const zen::TaskHandle waiter{ tasks.Launch(zen::TaskDesc{ .name = u8"PipeWaitFromWorker" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());
				pipe.Wait();
				waitReturned.store(true, std::memory_order::release);
			}) };

		// パイプの末尾は別のワーカーが実行中 = 引き取れない。待つ側のワーカーは完了まで待つ(CHECK は出さない)。
		std::this_thread::sleep_for(std::chrono::milliseconds{ 20 });
		EXPECT_FALSE(waitReturned.load(std::memory_order::acquire));
		EXPECT_FALSE(waiter.IsComplete());

		{
			std::scoped_lock lock{ mutex };
			releasePipeTask = true;
		}
		condition.notify_all();
		WaitForWorkers(waiter);
		pipeTask.Wait();

		EXPECT_TRUE(waitReturned.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, TaskPipeLaunchedFromSingleWorkerRunsInlineWithoutDeadlock)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskPipe pipe{ tasks, zen::TaskDesc{ .name = u8"WorkerPipe" } };
		std::mutex mutex{};
		std::vector<int> order{};
		std::atomic<bool> childRanOnWorker{ false };

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"NestedTaskPipe" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());

				for (int i{ 0 }; i < 8; ++i)
				{
					[[maybe_unused]] const zen::TaskHandle child{ pipe.Launch(zen::TaskDesc{ .name = u8"InlinePipeChild" }, [&, i]
						{
							childRanOnWorker.store(zen::TaskSystem::IsWorkerThread(), std::memory_order::release);
							std::lock_guard lock{ mutex };
							order.push_back(i);
						}) };
				}

				pipe.Wait();
				EXPECT_TRUE(pipe.IsComplete());
			}) };

		WaitForWorkers(parent);
		EXPECT_TRUE(parent.IsComplete());
		EXPECT_TRUE(childRanOnWorker.load(std::memory_order::acquire));

		std::lock_guard lock{ mutex };
		ASSERT_EQ(order.size(), 8u);
		for (int i{ 0 }; i < 8; ++i)
		{
			EXPECT_EQ(order[static_cast<size_t>(i)], i);
		}
	}

	TEST(TaskSystemTest, TaskGroupWaitsForAllTasks)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> completed{ 0 };

		zen::TaskGroup group{ tasks };
		for (int i{ 0 }; i < 32; ++i)
		{
			group.Launch(zen::TaskDesc{ .name = u8"GroupIncrement" }, [&completed]
				{
					completed.fetch_add(1, std::memory_order::acq_rel);
				});
		}

		EXPECT_EQ(group.GetTaskCount(), 32u);
		group.Wait();
		EXPECT_TRUE(group.IsComplete());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 32);
	}

	TEST(TaskSystemTest, EmptyTaskGroupIsComplete)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskGroup group{ tasks };

		group.Wait();

		EXPECT_EQ(group.GetTaskCount(), 0u);
		EXPECT_TRUE(group.IsComplete());
	}

	TEST(TaskSystemTest, TaskGroupWaitFromWorkerReportsCheckAndDoesNotBlock)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		zen::TaskEvent event{ zen::TaskDesc{ .name = u8"ExternalSignal" } };
		std::atomic<bool> waitReturned{ false };

		const zen::TaskHandle waiter{ tasks.Launch(zen::TaskDesc{ .name = u8"GroupWaitFromWorker" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());
				{
					zen::TaskGroup group{ tasks };
					group.Add(event.GetHandle());
				}
				waitReturned.store(true, std::memory_order::release);
			}) };

		WaitForWorkers(waiter);
		EXPECT_TRUE(waitReturned.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 1);
		EXPECT_EQ(
			GCapturedTaskSystemAssertionKind.load(std::memory_order::acquire),
			static_cast<int>(zen::AssertionKind::Check));

		EXPECT_TRUE(event.Signal());
	}

	TEST(TaskSystemTest, TaskGroupLaunchedFromSingleWorkerCompletesWithoutDeadlock)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> completed{ 0 };
		std::atomic<bool> childRanOnWorker{ false };

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"NestedTaskGroup" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());

				zen::TaskGroup group{ tasks };
				for (int i{ 0 }; i < 8; ++i)
				{
					group.Launch(zen::TaskDesc{ .name = u8"InlineChild" }, [&]
						{
							childRanOnWorker.store(zen::TaskSystem::IsWorkerThread(), std::memory_order::release);
							completed.fetch_add(1, std::memory_order::acq_rel);
						});
				}

				EXPECT_EQ(group.GetTaskCount(), 8u);
				group.Wait();
				EXPECT_TRUE(group.IsComplete());
			}) };

		WaitForWorkers(parent);
		EXPECT_TRUE(parent.IsComplete());
		EXPECT_TRUE(childRanOnWorker.load(std::memory_order::acquire));
		EXPECT_EQ(completed.load(std::memory_order::acquire), 8);
	}

	TEST(TaskSystemTest, WorkerWaitRunsQueuedWorkFromSamePool)
	{
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> childRan{ false };
		std::atomic<bool> childRanOnWorker{ false };

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"Parent" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());
				const zen::TaskHandle child{ tasks.Launch(zen::TaskDesc{ .name = u8"Child" }, [&]
					{
						childRanOnWorker.store(zen::TaskSystem::IsWorkerThread(), std::memory_order::release);
						childRan.store(true, std::memory_order::release);
					}) };
				child.Wait();
				EXPECT_TRUE(child.IsComplete());
			}) };

		WaitForWorkers(parent);

		EXPECT_TRUE(parent.IsComplete());
		EXPECT_TRUE(childRan.load(std::memory_order::acquire));
		EXPECT_TRUE(childRanOnWorker.load(std::memory_order::acquire));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, WaitRetractsQueuedTaskOnCallingThread)
	{
		// 唯一のワーカーを塞いだまま投げたタスクを待つ。引き取りが無ければ、ワーカーが空くまで終わらない。
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<bool> blockerStarted{ false };
		std::atomic<bool> releaseBlocker{ false };

		const zen::TaskHandle blocker{ tasks.Launch(zen::TaskDesc{ .name = u8"Blocker" }, [&]
			{
				blockerStarted.store(true, std::memory_order::release);
				while (!releaseBlocker.load(std::memory_order::acquire))
				{
					std::this_thread::yield();
				}
			}) };
		ASSERT_TRUE(WaitForCondition([&]
			{
				return blockerStarted.load(std::memory_order::acquire);
			}, std::chrono::seconds{ 2 }));

		std::thread::id ranOn{};
		const zen::TaskHandle queued{ tasks.Launch(zen::TaskDesc{ .name = u8"Queued" }, [&ranOn]
			{
				ranOn = std::this_thread::get_id();
			}) };

		// 引き取りが壊れたときにテストが止まらないよう、番人が 5 秒後にワーカーを解放する
		// (その場合はワーカーが実行するので、下の EXPECT が落ちる)。
		std::thread watchdog{ [&]
			{
				[[maybe_unused]] const bool done{ WaitForCondition([&]
					{
						return queued.IsComplete();
					}, std::chrono::seconds{ 5 }) };
				releaseBlocker.store(true, std::memory_order::release);
			} };

		queued.Wait();
		EXPECT_EQ(ranOn, std::this_thread::get_id()); // 実行したのは、待っていたこのスレッド

		watchdog.join();
		blocker.Wait();
	}

	TEST(TaskSystemTest, WorkerWaitRetractsPrerequisiteChain)
	{
		// 唯一のワーカーが、前提の鎖の末尾を待つ。前提を先に引き取れなければ、誰も実行できず終わらない。
		TaskSystemAssertionHandlerScope assertions{};
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::mutex mutex{};
		std::vector<int32_t> order{};

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"Parent" }, [&]
			{
				ASSERT_TRUE(zen::TaskSystem::IsWorkerThread());
				const zen::TaskHandle first{ tasks.Launch(zen::TaskDesc{ .name = u8"First" }, [&]
					{
						std::lock_guard lock{ mutex };
						order.push_back(1);
					}) };
				const zen::TaskHandle second{ tasks.LaunchAfter(zen::TaskDesc{ .name = u8"Second" }, first, [&]
					{
						std::lock_guard lock{ mutex };
						order.push_back(2);
					}) };
				const zen::TaskHandle third{ tasks.LaunchAfter(zen::TaskDesc{ .name = u8"Third" }, second, [&]
					{
						std::lock_guard lock{ mutex };
						order.push_back(3);
					}) };

				third.Wait();
				EXPECT_TRUE(third.IsComplete());
			}) };

		WaitForWorkers(parent);

		std::lock_guard lock{ mutex };
		EXPECT_EQ(order, (std::vector<int32_t>{ 1, 2, 3 }));
		EXPECT_EQ(GCapturedTaskSystemAssertionCount.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, TaskGroupLaunchedFromWorkerRunsChildrenInParallel)
	{
		// ワーカー上の TaskGroup の子が並列に回ること。子が直列(その場で実行)に回るなら、互いの開始を見られず時間切れになる。
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		std::atomic<int32_t> started{ 0 };
		std::atomic<int32_t> sawBoth{ 0 };

		const zen::TaskHandle parent{ tasks.Launch(zen::TaskDesc{ .name = u8"NestedParallel" }, [&]
			{
				zen::TaskGroup group{ tasks };
				for (int32_t child{ 0 }; child < 2; ++child)
				{
					group.Launch(zen::TaskDesc{ .name = u8"Child" }, [&]
						{
							started.fetch_add(1, std::memory_order::acq_rel);
							if (WaitForCondition([&]
								{
									return started.load(std::memory_order::acquire) == 2;
								}, std::chrono::seconds{ 2 }))
							{
								sawBoth.fetch_add(1, std::memory_order::acq_rel);
							}
						});
				}
				group.Wait();
			}) };

		WaitForWorkers(parent);
		EXPECT_EQ(sawBoth.load(std::memory_order::acquire), 2);
	}

	TEST(TaskSystemTest, ParallelForCalledFromSingleWorkerCompletesWithoutDeadlock)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		constexpr size_t Count{ 64 };
		std::vector<std::atomic<int>> visits(Count);
		std::atomic<int> rangeCalls{ 0 };
		std::atomic<bool> ranOnWorker{ false };

		const zen::TaskHandle handle{ tasks.Launch(zen::TaskDesc{ .name = u8"NestedParallelFor" }, [&]
			{
				ranOnWorker.store(zen::TaskSystem::IsWorkerThread(), std::memory_order::release);
				zen::ParallelFor(tasks, zen::ParallelForDesc{ .debugName = u8"NestedVisitRange", .count = Count, .minBatchSize = 7 },
					[&](const size_t begin, const size_t end)
					{
						EXPECT_TRUE(zen::TaskSystem::IsWorkerThread());
						EXPECT_LT(begin, end);
						EXPECT_LE(end, visits.size());
						rangeCalls.fetch_add(1, std::memory_order::acq_rel);
						for (size_t i{ begin }; i < end; ++i)
						{
							visits[i].fetch_add(1, std::memory_order::acq_rel);
						}
					});
			}) };

		WaitForWorkers(handle);
		EXPECT_TRUE(ranOnWorker.load(std::memory_order::acquire));
		EXPECT_GT(rangeCalls.load(std::memory_order::acquire), 0);
		for (const std::atomic<int>& visit : visits)
		{
			EXPECT_EQ(visit.load(std::memory_order::acquire), 1);
		}
	}

	TEST(TaskSystemTest, ParallelForIgnoresEmptyRange)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> calls{ 0 };

		zen::ParallelFor(tasks, zen::ParallelForDesc{ .debugName = u8"EmptyParallelFor", .count = 0, .minBatchSize = 1 },
			[&calls](size_t, size_t)
			{
				calls.fetch_add(1, std::memory_order::acq_rel);
			});

		EXPECT_EQ(calls.load(std::memory_order::acquire), 0);
	}

	TEST(TaskSystemTest, ParallelForProcessesEveryIndexExactlyOnce)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 3, .debugName = u8"TaskSystemTest" } };
		constexpr size_t Count{ 257 };
		std::vector<std::atomic<int>> visits(Count);

		zen::ParallelFor(tasks, zen::ParallelForDesc{ .debugName = u8"VisitRange", .count = Count, .minBatchSize = 17 },
			[&visits](const size_t begin, const size_t end)
			{
				EXPECT_LT(begin, end);
				EXPECT_LE(end, visits.size());
				for (size_t i{ begin }; i < end; ++i)
				{
					visits[i].fetch_add(1, std::memory_order::acq_rel);
				}
			});

		for (const std::atomic<int>& visit : visits)
		{
			EXPECT_EQ(visit.load(std::memory_order::acquire), 1);
		}
	}

	TEST(TaskSystemTest, ParallelForUsesSingleChunkWhenCountIsSmallerThanMinimumBatch)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 4, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> calls{ 0 };

		zen::ParallelFor(tasks, zen::ParallelForDesc{ .debugName = u8"SmallParallelFor", .count = 5, .minBatchSize = 64 },
			[&calls](const size_t begin, const size_t end)
			{
				EXPECT_EQ(begin, 0u);
				EXPECT_EQ(end, 5u);
				calls.fetch_add(1, std::memory_order::acq_rel);
			});

		EXPECT_EQ(calls.load(std::memory_order::acquire), 1);
	}
}
