#include <gtest/gtest.h>

#include <ZnCore/Memory/Memory.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

namespace
{
	uint64_t GTraceAllocations{ 0 };
	uint64_t GTraceFrees{ 0 };
	size_t GTraceBytes{ 0 };
	uint64_t GOutOfMemoryReports{ 0 };
	zen::Memory::OutOfMemoryInfo GLastOutOfMemoryInfo{};

	void OnTraceAllocate(const void*, const size_t size, zen::Memory::Tag) noexcept
	{
		++GTraceAllocations;
		GTraceBytes += size;
	}

	void OnTraceFree(const void*, zen::Memory::Tag) noexcept
	{
		++GTraceFrees;
	}

	void OnOutOfMemory(const zen::Memory::OutOfMemoryInfo& info, void*) noexcept
	{
		++GOutOfMemoryReports;
		GLastOutOfMemoryInfo = info;
	}

	TEST(MemoryTest, ReportsConfiguredAllocatorBackend)
	{
#if ZEN_MEMORY_BACKEND_MIMALLOC
		EXPECT_EQ(
			zen::Memory::GetAllocatorBackend(),
			zen::Memory::AllocatorBackend::Mimalloc);
#else
		EXPECT_EQ(
			zen::Memory::GetAllocatorBackend(),
			zen::Memory::AllocatorBackend::System);
#endif
	}

	TEST(MemoryTest, TracksAllocationSizeAlignmentAndLifetime)
	{
#if ZEN_MEMORY_TRACKING
		const zen::Memory::ScopedLeakTracking tracking{};
#endif
		const zen::Memory::Snapshot before{ zen::Memory::CaptureSnapshot() };
		void* const pointer{
			zen::Memory::Allocate(137, 64, zen::Memory::Tag::Core) };

		ASSERT_NE(pointer, nullptr);
		EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % 64, 0u);
		EXPECT_EQ(zen::Memory::AllocationSize(pointer), 137u);
#if ZEN_MEMORY_TRACKING
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 1u);
#endif
		// 追跡の無い構成の代わりの検査: 件数の差分(単一スレッドのテストに限る)。
		EXPECT_EQ(zen::Memory::CaptureSnapshot().allocationCount - before.allocationCount, 1u);

		zen::Memory::Deallocate(pointer);
#if ZEN_MEMORY_TRACKING
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 0u);
#endif
		EXPECT_EQ(zen::Memory::CaptureSnapshot().allocationCount, before.allocationCount);
	}

	TEST(MemoryTest, TotalAllocationsCountsAllocateAndFreeEvenWhenBalanced)
	{
		// 「この区間で確保しない」の検査は累積の確保回数で行う(残数は確保 + 即解放で変わらない)。
		const zen::Memory::Snapshot before{ zen::Memory::CaptureSnapshot() };
		zen::Memory::Deallocate(zen::Memory::Allocate(32));
		const zen::Memory::Snapshot after{ zen::Memory::CaptureSnapshot() };
		EXPECT_EQ(after.allocationCount, before.allocationCount);
		EXPECT_EQ(after.totalAllocations - before.totalAllocations, 1u);
	}

#if ZEN_MEMORY_TRACKING
	// ===== リーク追跡(既定は無効・有効にした後だけつなぐ。MemoryProfiling.md §3)=====

	TEST(MemoryTest, LeakTrackingIsOffByDefaultAndSnapshotRecordsTheSession)
	{
		EXPECT_EQ(zen::Memory::CaptureSnapshot().leakTrackingGeneration, 0u);
		const zen::Memory::ScopedLeakTracking tracking{};
		const uint64_t generation{ zen::Memory::CaptureSnapshot().leakTrackingGeneration };
		EXPECT_NE(generation, 0u);
		{
			// 入れ子は世代を進めない。
			const zen::Memory::ScopedLeakTracking nested{};
			EXPECT_EQ(zen::Memory::CaptureSnapshot().leakTrackingGeneration, generation);
		}
		EXPECT_EQ(zen::Memory::CaptureSnapshot().leakTrackingGeneration, generation);
	}

	TEST(MemoryTest, AllocationsBeforeTrackingAreNotCountedAndCanBeFreedLater)
	{
		void* const early{ zen::Memory::Allocate(64) };
		const zen::Memory::ScopedLeakTracking tracking{};
		const zen::Memory::Snapshot before{ zen::Memory::CaptureSnapshot() };
		void* const late{ zen::Memory::Allocate(64) };
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 1u);
		zen::Memory::Deallocate(early); // 追跡前の確保の解放は何もしない
		zen::Memory::Deallocate(late);
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 0u);
	}

	TEST(MemoryTest, StoppingDiscardsTheTableAndLaterFreesAreSafe)
	{
		void* tracked{ nullptr };
		{
			const zen::Memory::ScopedLeakTracking tracking{};
			tracked = zen::Memory::Allocate(64);
		} // ここで表が捨てられる(印は下ろされる)
		zen::Memory::Deallocate(tracked); // 捨てた後の解放でリストを壊さない

		const zen::Memory::ScopedLeakTracking again{};
		const zen::Memory::Snapshot before{ zen::Memory::CaptureSnapshot() };
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 0u);
	}

	TEST(MemoryTest, LeakCheckWithoutTrackingAbortsInsteadOfReportingZero)
	{
		// 有効化を忘れた検査を 0 件で通さない(故障注入:「有効化を外す」)。
		GTEST_FLAG_SET(death_test_style, "threadsafe");
		const zen::Memory::Snapshot untracked{ zen::Memory::CaptureSnapshot() };
		EXPECT_DEATH(
			{ [[maybe_unused]] const uint64_t count{ zen::Memory::OutstandingAllocationsSince(untracked) }; },
			"leak-tracking session");
	}

	TEST(MemoryTest, ConcurrentAllocationsWhileTrackingTogglesKeepTheTableConsistent)
	{
		// 開始・停止と確保・解放を別スレッドで交差させる。終わった後に、表が壊れていないこと(数え直せること)を見る。
		std::atomic<bool> running{ true };
		std::atomic<uint64_t> allocations{ 0 };
		std::vector<std::thread> workers{};
		for (uint32_t index{ 0 }; index < 4; ++index)
		{
			workers.emplace_back([&running, &allocations]
			{
				std::vector<void*> held{};
				held.reserve(128);
				while (running.load(std::memory_order_relaxed))
				{
					held.push_back(zen::Memory::Allocate(48));
					allocations.fetch_add(1, std::memory_order_relaxed);
					if (held.size() > 64)
					{
						for (void* pointer : held)
						{
							zen::Memory::Deallocate(pointer);
						}
						held.clear();
					}
				}
				for (void* pointer : held)
				{
					zen::Memory::Deallocate(pointer);
				}
			});
		}
		// ワーカーが実際に確保している間に切り替えを繰り返す(確保が 20 万回に達するまで。切り替えだけが先に終わらないように)。
		uint64_t rounds{ 0 };
		while (allocations.load(std::memory_order_relaxed) < 200'000 || rounds < 200)
		{
			const zen::Memory::ScopedLeakTracking tracking{};
			std::this_thread::yield();
			++rounds;
		}
		running.store(false, std::memory_order_relaxed);
		for (std::thread& worker : workers)
		{
			worker.join();
		}

		const zen::Memory::ScopedLeakTracking tracking{};
		const zen::Memory::Snapshot before{ zen::Memory::CaptureSnapshot() };
		void* const pointer{ zen::Memory::Allocate(16) };
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 1u);
		zen::Memory::Deallocate(pointer);
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 0u);
	}
#endif

	TEST(MemoryTest, DefaultAlignmentMatchesOperatorNewContract)
	{
		// 素の operator new と同じ契約: 既定整列は __STDCPP_DEFAULT_NEW_ALIGNMENT__(=16)。
		// MSVC x64 の alignof(std::max_align_t) は 8 しかなく、最適化ビルドは new の戻り値に
		// 16バイト整列を前提とした SIMD store を出すため、8 だと Profile/Retail だけが落ちる。
		for (const size_t size : { size_t{ 1 }, size_t{ 8 }, size_t{ 24 }, size_t{ 128 }, size_t{ 137 } })
		{
			void* const pointer{ zen::Memory::Allocate(size) };
			ASSERT_NE(pointer, nullptr);
			EXPECT_EQ(
				reinterpret_cast<uintptr_t>(pointer) % __STDCPP_DEFAULT_NEW_ALIGNMENT__, 0u);
			zen::Memory::Deallocate(pointer);
		}
	}

	TEST(MemoryTest, ReallocatePreservesExistingBytes)
	{
		void* pointer{ zen::Memory::Allocate(8, 32, zen::Memory::Tag::Containers) };
		ASSERT_NE(pointer, nullptr);
		std::memset(pointer, 0x5A, 8);

		pointer = zen::Memory::Reallocate(pointer, 32, 32, zen::Memory::Tag::Containers);
		ASSERT_NE(pointer, nullptr);
		EXPECT_EQ(zen::Memory::AllocationSize(pointer), 32u);
		const uint8_t* const bytes{ static_cast<const uint8_t*>(pointer) };
		for (size_t index{ 0 }; index < 8; ++index)
		{
			EXPECT_EQ(bytes[index], 0x5A);
		}
		zen::Memory::Deallocate(pointer);
	}

	TEST(MemoryTest, TraceHooksReceiveBalancedEvents)
	{
		const zen::Memory::TraceHooks hooks{
			.onAllocate = &OnTraceAllocate,
			.onFree = &OnTraceFree,
		};

		GTraceAllocations = 0;
		GTraceFrees = 0;
		GTraceBytes = 0;
		zen::Memory::SetTraceHooks(&hooks);
		void* const pointer{ zen::Memory::Allocate(48) };
		zen::Memory::Deallocate(pointer);
		zen::Memory::SetTraceHooks(nullptr);

		EXPECT_EQ(GTraceAllocations, 1u);
		EXPECT_EQ(GTraceFrees, 1u);
		EXPECT_EQ(GTraceBytes, 48u);
	}

	TEST(MemoryTest, ZeroSizeOddAlignmentAndNullOperationsAreWellDefined)
	{
		EXPECT_EQ(zen::Memory::AllocationSize(nullptr), 0u);
		zen::Memory::Deallocate(nullptr);

		void* const pointer{ zen::Memory::Allocate(0, 24) };
		ASSERT_NE(pointer, nullptr);
		EXPECT_EQ(zen::Memory::AllocationSize(pointer), 1u);
		EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % 32u, 0u);
		zen::Memory::Deallocate(pointer);
	}

	TEST(MemoryTest, ReallocateHandlesNullZeroAndFailureWithoutLosingOwnership)
	{
		void* pointer{ zen::Memory::Reallocate(nullptr, 16, alignof(uint64_t)) };
		ASSERT_NE(pointer, nullptr);
		EXPECT_EQ(zen::Memory::AllocationSize(pointer), 16u);
		EXPECT_EQ(zen::Memory::Reallocate(pointer, 0, alignof(uint64_t)), nullptr);

		pointer = zen::Memory::Allocate(8, alignof(uint64_t));
		ASSERT_NE(pointer, nullptr);
		static_cast<uint8_t*>(pointer)[0] = 0x5A;

		void* const failed{
			zen::Memory::Reallocate(
				pointer,
				std::numeric_limits<size_t>::max(),
				alignof(uint64_t)) };
		EXPECT_EQ(failed, nullptr);
		EXPECT_EQ(zen::Memory::AllocationSize(pointer), 8u);
		EXPECT_EQ(static_cast<uint8_t*>(pointer)[0], 0x5A);
		zen::Memory::Deallocate(pointer);
	}

	TEST(MemoryTest, AllocationFailureReportsOutOfMemoryDiagnostics)
	{
		GOutOfMemoryReports = 0;
		GLastOutOfMemoryInfo = {};
		zen::Memory::SetOutOfMemoryHandler(&OnOutOfMemory);

		void* const pointer{
			zen::Memory::Allocate(
				std::numeric_limits<size_t>::max(),
				alignof(uint64_t),
				zen::Memory::Tag::Core) };
		zen::Memory::SetOutOfMemoryHandler(nullptr);

		EXPECT_EQ(pointer, nullptr);
		EXPECT_EQ(GOutOfMemoryReports, 1u);
		ASSERT_NE(GLastOutOfMemoryInfo.reason, nullptr);
		EXPECT_STREQ(GLastOutOfMemoryInfo.reason, "allocation size overflow");
		EXPECT_EQ(GLastOutOfMemoryInfo.size, std::numeric_limits<size_t>::max());
		EXPECT_EQ(GLastOutOfMemoryInfo.alignment, alignof(uint64_t));
		EXPECT_EQ(GLastOutOfMemoryInfo.tag, zen::Memory::Tag::Core);
		EXPECT_NE(GLastOutOfMemoryInfo.file, nullptr);
		EXPECT_NE(GLastOutOfMemoryInfo.function, nullptr);
	}
}
