#include <gtest/gtest.h>

#include <ZnCore/Memory/Memory.h>

#include <cstdint>
#include <cstring>
#include <limits>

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
		const zen::Memory::Snapshot before{ zen::Memory::CaptureSnapshot() };
		void* const pointer{
			zen::Memory::Allocate(137, 64, zen::Memory::Tag::Core) };

		ASSERT_NE(pointer, nullptr);
		EXPECT_EQ(reinterpret_cast<uintptr_t>(pointer) % 64, 0u);
		EXPECT_EQ(zen::Memory::AllocationSize(pointer), 137u);
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 1u);

		zen::Memory::Deallocate(pointer);
		EXPECT_EQ(zen::Memory::OutstandingAllocationsSince(before), 0u);
	}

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
