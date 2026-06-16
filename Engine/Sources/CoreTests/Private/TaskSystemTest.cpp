#include <ZnCore/Tasks/TaskSystem.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
	TEST(TaskSystemTest, DefaultConstructedHandleIsComplete)
	{
		const zen::TaskHandle handle{};

		EXPECT_FALSE(handle.IsValid());
		EXPECT_TRUE(handle.IsComplete());
		handle.Wait();
	}

	TEST(TaskSystemTest, LaunchRunsTaskAndCompletesHandle)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 1, .debugName = u8"TaskSystemTest" } };
		std::atomic<int> value{ 0 };

		const zen::TaskHandle handle{ tasks.Launch(u8"SetValue", [&value]
			{
				value.store(42, std::memory_order::release);
			}) };

		EXPECT_TRUE(handle.IsValid());
		handle.Wait();
		EXPECT_TRUE(handle.IsComplete());
		EXPECT_EQ(value.load(std::memory_order::acquire), 42);
	}

	TEST(TaskSystemTest, MultipleWorkersRunTasksConcurrently)
	{
		zen::TaskSystem tasks{ zen::TaskSystemDesc{ .workerCount = 2, .debugName = u8"TaskSystemTest" } };

		std::mutex mutex{};
		std::condition_variable condition{};
		int started{ 0 };
		bool releaseTasks{ false };

		const zen::TaskHandle first{ tasks.Launch(u8"First", [&]
			{
				std::unique_lock lock{ mutex };
				++started;
				condition.notify_all();
				condition.wait(lock, [&] { return releaseTasks; });
			}) };

		const zen::TaskHandle second{ tasks.Launch(u8"Second", [&]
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
			handles.emplace_back(tasks.Launch(u8"Increment", [&completed]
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
}
