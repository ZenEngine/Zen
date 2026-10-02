#include <cstddef>
#include <gtest/gtest.h>

#include <ZnCore/Memory/FrameTempAllocator.h>
#include <ZnCore/Memory/Memory.h>

#include <barrier>
#include <cstdint>
#include <thread>

namespace
{
	TEST(FrameTempAllocatorTest, AlignsAllocationsAndReusesPagesAfterReset)
	{
		zen::FrameTempAllocator::Reset();

		void* const first{ zen::FrameTempAllocator::Allocate(17, 64) };
		void* const second{ zen::FrameTempAllocator::Allocate(9, 32) };
		ASSERT_NE(first, nullptr);
		ASSERT_NE(second, nullptr);
		EXPECT_EQ(reinterpret_cast<uintptr_t>(first) % 64u, 0u);
		EXPECT_EQ(reinterpret_cast<uintptr_t>(second) % 32u, 0u);
		EXPECT_EQ(zen::FrameTempAllocator::GetUsedBytes(), 26u);

		const size_t pageCount{ zen::FrameTempAllocator::GetPageCount() };
		const size_t reservedBytes{ zen::FrameTempAllocator::GetReservedBytes() };
		zen::FrameTempAllocator::Reset();

		EXPECT_EQ(zen::FrameTempAllocator::GetUsedBytes(), 0u);
		EXPECT_EQ(zen::FrameTempAllocator::GetPageCount(), pageCount);
		EXPECT_EQ(zen::FrameTempAllocator::GetReservedBytes(), reservedBytes);
		EXPECT_EQ(zen::FrameTempAllocator::Allocate(17, 64), first);
	}

	TEST(FrameTempAllocatorTest, LargeAllocationsAddReusablePages)
	{
		zen::FrameTempAllocator::Reset();
		const size_t initialPages{ zen::FrameTempAllocator::GetPageCount() };
		const size_t allocationSize{ zen::FrameTempAllocator::DefaultPageSize + 1024 };

		void* const allocation{
			zen::FrameTempAllocator::Allocate(allocationSize, 128) };
		ASSERT_NE(allocation, nullptr);
		EXPECT_EQ(reinterpret_cast<uintptr_t>(allocation) % 128u, 0u);
		EXPECT_GE(zen::FrameTempAllocator::GetPageCount(), initialPages + 1);
		EXPECT_EQ(zen::FrameTempAllocator::GetUsedBytes(), allocationSize);

		const size_t pageCount{ zen::FrameTempAllocator::GetPageCount() };
		zen::FrameTempAllocator::Reset();
		EXPECT_EQ(zen::FrameTempAllocator::GetPageCount(), pageCount);
		EXPECT_EQ(zen::FrameTempAllocator::GetUsedBytes(), 0u);
	}

	TEST(FrameTempAllocatorTest, EachThreadUsesAnIndependentArena)
	{
		zen::FrameTempAllocator::Reset();
		void* const mainAllocation{
			zen::FrameTempAllocator::Allocate(32, 16) };
		const size_t mainUsedBytes{
			zen::FrameTempAllocator::GetUsedBytes() };

		void* workerAllocation{ nullptr };
		size_t workerUsedBytes{ 0 };
		std::thread worker{
			[&workerAllocation, &workerUsedBytes]
			{
				workerAllocation = zen::FrameTempAllocator::Allocate(96, 64);
				workerUsedBytes = zen::FrameTempAllocator::GetUsedBytes();
			} };
		worker.join();

		ASSERT_NE(mainAllocation, nullptr);
		ASSERT_NE(workerAllocation, nullptr);
		EXPECT_NE(mainAllocation, workerAllocation);
		EXPECT_EQ(workerUsedBytes, 96u);
		EXPECT_EQ(zen::FrameTempAllocator::GetUsedBytes(), mainUsedBytes);
	}

	TEST(FrameTempAllocatorTest, GlobalResetLazilyResetsWorkerArenas)
	{
		zen::FrameTempAllocator::Reset();
		const uint64_t initialGeneration{
			zen::FrameTempAllocator::GetFrameGeneration() };
		std::barrier synchronizationPoint{ 2 };
		void* beforeReset{ nullptr };
		void* afterReset{ nullptr };
		size_t usedAfterReset{ 0 };

		std::thread worker{
			[&]
			{
				beforeReset = zen::FrameTempAllocator::Allocate(48, 32);
				synchronizationPoint.arrive_and_wait();
				synchronizationPoint.arrive_and_wait();
				afterReset = zen::FrameTempAllocator::Allocate(48, 32);
				usedAfterReset = zen::FrameTempAllocator::GetUsedBytes();
			} };

		synchronizationPoint.arrive_and_wait();
		zen::FrameTempAllocator::Reset();
		EXPECT_GT(
			zen::FrameTempAllocator::GetFrameGeneration(),
			initialGeneration);
		synchronizationPoint.arrive_and_wait();
		worker.join();

		EXPECT_EQ(afterReset, beforeReset);
		EXPECT_EQ(usedAfterReset, 48u);
	}

	TEST(FrameTempAllocatorTest, ThreadExitReleasesItsRetainedPages)
	{
		zen::FrameTempAllocator::Reset();
#if ZEN_MEMORY_TRACKING
		const zen::Memory::ScopedLeakTracking tracking{};
#endif
		const zen::Memory::Snapshot before{
			zen::Memory::CaptureSnapshot() };

		std::thread worker{
			[]
			{
				void* const allocation{
					zen::FrameTempAllocator::Allocate(
						zen::FrameTempAllocator::DefaultPageSize * 2,
						64) };
				ASSERT_NE(allocation, nullptr);
			} };
		worker.join();

#if ZEN_MEMORY_TRACKING
		EXPECT_EQ(
			zen::Memory::OutstandingAllocationsSince(before),
			0u);
#endif
		// 追跡の無い構成の代わりの検査: 件数の差分(このテストの間に他スレッドの確保は無い)。
		EXPECT_EQ(zen::Memory::CaptureSnapshot().allocationCount, before.allocationCount);
	}

	TEST(FrameTempAllocatorTest, CurrentThreadResetDoesNotAdvanceGeneration)
	{
		zen::FrameTempAllocator::Reset();
		const uint64_t generation{
			zen::FrameTempAllocator::GetFrameGeneration() };
		void* const first{
			zen::FrameTempAllocator::Allocate(24, 16) };

		zen::FrameTempAllocator::ResetCurrentThread();

		EXPECT_EQ(
			zen::FrameTempAllocator::GetFrameGeneration(),
			generation);
		EXPECT_EQ(
			zen::FrameTempAllocator::Allocate(24, 16),
			first);
	}
}
