#include <ZnCore/Tasks/ThreadPool.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace
{
	TEST(ThreadPoolTest, EnqueueRunsWork)
	{
		zen::ThreadPool pool{ zen::ThreadPoolDesc{ .workerCount = 1, .debugName = u8"ThreadPoolTest" } };
		std::mutex mutex{};
		std::condition_variable condition{};
		bool ran{ false };

		pool.Enqueue(u8"Run", [&]
			{
				{
					std::lock_guard lock{ mutex };
					ran = true;
				}
				condition.notify_one();
			});

		std::unique_lock lock{ mutex };
		EXPECT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return ran; }));
	}

	TEST(ThreadPoolTest, MultipleWorkersRunWorkConcurrently)
	{
		zen::ThreadPool pool{ zen::ThreadPoolDesc{ .workerCount = 2, .debugName = u8"ThreadPoolTest" } };

		std::mutex mutex{};
		std::condition_variable condition{};
		int started{ 0 };
		bool releaseWork{ false };

		const auto blockingWork = [&]
		{
			std::unique_lock lock{ mutex };
			++started;
			condition.notify_all();
			condition.wait(lock, [&] { return releaseWork; });
		};

		pool.Enqueue(u8"First", blockingWork);
		pool.Enqueue(u8"Second", blockingWork);

		{
			std::unique_lock lock{ mutex };
			ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds{ 2 }, [&] { return started == 2; }));
			releaseWork = true;
		}
		condition.notify_all();
	}

	TEST(ThreadPoolTest, ShutdownDrainsQueuedWork)
	{
		zen::ThreadPool pool{ zen::ThreadPoolDesc{ .workerCount = 1, .debugName = u8"ThreadPoolTest" } };
		std::atomic<int> completed{ 0 };

		for (int i{ 0 }; i < 16; ++i)
		{
			pool.Enqueue(u8"Increment", [&completed]
				{
					completed.fetch_add(1, std::memory_order::acq_rel);
				});
		}

		pool.Shutdown();

		EXPECT_TRUE(pool.IsShutdownRequested());
		EXPECT_EQ(completed.load(std::memory_order::acquire), 16);
	}
}
