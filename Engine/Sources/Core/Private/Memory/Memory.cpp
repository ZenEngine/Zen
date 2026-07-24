#include <ZnCore/Memory/Memory.h>

#include "MemoryBackend.h"
#include <ZnCore/Windows/WindowsMisc.h>

#include <ZnCore/Hal/PlatformMisc.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <source_location>
#include <string_view>

namespace zen::Memory
{
	namespace
	{
		constexpr uint64_t AllocationMagic{ 0x5A454E4D454D4F52ull };

		struct alignas(std::max_align_t) AllocationHeader final
		{
			uint64_t magic;
			uint64_t id;
			size_t requestedSize;
			size_t alignment;
			void* backendPointer;
			Tag tag;
			const char* file;
			const char* function;
			uint32_t line;
			AllocationHeader* previous;
			AllocationHeader* next;
		};

		class SpinLock final
		{
		public:
			void Lock() noexcept
			{
				while (_flag.test_and_set(std::memory_order_acquire))
				{
				}
			}

			void Unlock() noexcept
			{
				_flag.clear(std::memory_order_release);
			}

		private:
			std::atomic_flag _flag = ATOMIC_FLAG_INIT;
		};

		class ScopedLock final
		{
		public:
			explicit ScopedLock(SpinLock& lock) noexcept
				: _lock{ lock }
			{
				_lock.Lock();
			}

			~ScopedLock()
			{
				_lock.Unlock();
			}

		private:
			SpinLock& _lock;
		};

		SpinLock GAllocationLock{};
		AllocationHeader* GAllocationHead{ nullptr };
		std::atomic<uint64_t> GAllocationCount{ 0 };
		std::atomic<uint64_t> GAllocatedBytes{ 0 };
		std::atomic<uint64_t> GNextAllocationId{ 1 };
		std::atomic<const TraceHooks*> GTraceHooks{ nullptr };
		std::atomic<OutOfMemoryHandler> GOutOfMemoryHandler{ nullptr };
		std::atomic<void*> GOutOfMemoryContext{ nullptr };

		[[nodiscard]] size_t NormalizeAlignment(size_t alignment) noexcept
		{
			if (alignment < alignof(AllocationHeader))
			{
				alignment = alignof(AllocationHeader);
			}
			if ((alignment & (alignment - 1)) == 0)
			{
				return alignment;
			}

			size_t powerOfTwo{ 1 };
			while (powerOfTwo < alignment && powerOfTwo <= (std::numeric_limits<size_t>::max)() / 2)
			{
				powerOfTwo *= 2;
			}
			return powerOfTwo;
		}

		[[nodiscard]] AllocationHeader* HeaderFromPointer(const void* pointer) noexcept
		{
			return reinterpret_cast<AllocationHeader*>(
				reinterpret_cast<uintptr_t>(pointer) - sizeof(AllocationHeader));
		}

		void LinkAllocation(AllocationHeader* header) noexcept
		{
			const ScopedLock lock{ GAllocationLock };
			header->previous = nullptr;
			header->next = GAllocationHead;
			if (GAllocationHead)
			{
				GAllocationHead->previous = header;
			}
			GAllocationHead = header;
		}

		void UnlinkAllocation(AllocationHeader* header) noexcept
		{
			const ScopedLock lock{ GAllocationLock };
			if (header->previous)
			{
				header->previous->next = header->next;
			}
			else
			{
				GAllocationHead = header->next;
			}
			if (header->next)
			{
				header->next->previous = header->previous;
			}
		}
	}

	void* Allocate(
		size_t size,
		size_t alignment,
		const Tag tag,
		const std::source_location location) noexcept
	{
		if (size == 0)
		{
			size = 1;
		}
		alignment = NormalizeAlignment(alignment);
		if (size > (std::numeric_limits<size_t>::max)() - sizeof(AllocationHeader) - alignment)
		{
			ReportOutOfMemory("allocation size overflow", size, alignment, tag, location);
			return nullptr;
		}

		const size_t backendSize{ size + sizeof(AllocationHeader) + alignment - 1 };
		void* const backendPointer{ Backend::Allocate(backendSize) };
		if (!backendPointer)
		{
			ReportOutOfMemory("backend allocator returned null", size, alignment, tag, location);
			return nullptr;
		}

		const uintptr_t firstUserAddress{
			reinterpret_cast<uintptr_t>(backendPointer) + sizeof(AllocationHeader) };
		const uintptr_t userAddress{ (firstUserAddress + alignment - 1) & ~(alignment - 1) };
		AllocationHeader* const header{
			reinterpret_cast<AllocationHeader*>(userAddress - sizeof(AllocationHeader)) };

		header->magic = AllocationMagic;
		header->id = GNextAllocationId.fetch_add(1, std::memory_order_relaxed);
		header->requestedSize = size;
		header->alignment = alignment;
		header->backendPointer = backendPointer;
		header->tag = tag;
		header->file = location.file_name();
		header->function = location.function_name();
		header->line = location.line();
		LinkAllocation(header);

		GAllocationCount.fetch_add(1, std::memory_order_relaxed);
		GAllocatedBytes.fetch_add(size, std::memory_order_relaxed);

		void* const pointer{ reinterpret_cast<void*>(userAddress) };
		if (const TraceHooks* hooks = GTraceHooks.load(std::memory_order_acquire);
			hooks && hooks->onAllocate)
		{
			hooks->onAllocate(pointer, size, tag);
		}
		return pointer;
	}

	void Deallocate(void* pointer) noexcept
	{
		if (!pointer)
		{
			return;
		}

		AllocationHeader* const header{ HeaderFromPointer(pointer) };
		if (header->magic != AllocationMagic)
		{
			std::fputs("Memory::Deallocate received a pointer not owned by Zen memory.\n", stderr);
			std::abort();
		}

		if (const TraceHooks* hooks = GTraceHooks.load(std::memory_order_acquire);
			hooks && hooks->onFree)
		{
			hooks->onFree(pointer, header->tag);
		}

		UnlinkAllocation(header);
		GAllocationCount.fetch_sub(1, std::memory_order_relaxed);
		GAllocatedBytes.fetch_sub(header->requestedSize, std::memory_order_relaxed);
		void* const backendPointer{ header->backendPointer };
		header->magic = 0;
		Backend::Deallocate(backendPointer);
	}

	void* Reallocate(
		void* pointer,
		const size_t newSize,
		const size_t alignment,
		const Tag tag,
		const std::source_location location) noexcept
	{
		if (!pointer)
		{
			return Allocate(newSize, alignment, tag, location);
		}
		if (newSize == 0)
		{
			Deallocate(pointer);
			return nullptr;
		}

		const size_t oldSize{ AllocationSize(pointer) };
		void* const replacement{ Allocate(newSize, alignment, tag, location) };
		if (!replacement)
		{
			return nullptr;
		}
		std::memcpy(replacement, pointer, oldSize < newSize ? oldSize : newSize);
		Deallocate(pointer);
		return replacement;
	}

	size_t AllocationSize(const void* pointer) noexcept
	{
		if (!pointer)
		{
			return 0;
		}
		const AllocationHeader* const header{ HeaderFromPointer(pointer) };
		return header->magic == AllocationMagic ? header->requestedSize : 0;
	}

	AllocatorBackend GetAllocatorBackend() noexcept
	{
		return Backend::GetKind();
	}

	Snapshot CaptureSnapshot() noexcept
	{
		return Snapshot{
			.allocationCount = GAllocationCount.load(std::memory_order_relaxed),
			.allocatedBytes = GAllocatedBytes.load(std::memory_order_relaxed),
			.nextAllocationId = GNextAllocationId.load(std::memory_order_relaxed),
		};
	}

	uint64_t OutstandingAllocationsSince(const Snapshot& snapshot) noexcept
	{
		uint64_t count{ 0 };
		const ScopedLock lock{ GAllocationLock };
		for (const AllocationHeader* header = GAllocationHead; header; header = header->next)
		{
			if (header->id >= snapshot.nextAllocationId)
			{
				++count;
			}
		}
		return count;
	}

	void DumpLeaks() noexcept
	{
		const ScopedLock lock{ GAllocationLock };
		if (!GAllocationHead)
		{
			std::fputs("[Memory] No outstanding allocations.\n", stderr);
			return;
		}

		std::fprintf(
			stderr,
			"[Memory] Outstanding allocations: %llu, bytes: %llu\n",
			static_cast<unsigned long long>(GAllocationCount.load(std::memory_order_relaxed)),
			static_cast<unsigned long long>(GAllocatedBytes.load(std::memory_order_relaxed)));
		for (const AllocationHeader* header = GAllocationHead; header; header = header->next)
		{
			std::fprintf(
				stderr,
				"  #%llu: %zu bytes, tag=%u at %s(%u) in %s\n",
				static_cast<unsigned long long>(header->id),
				header->requestedSize,
				static_cast<unsigned int>(header->tag),
				header->file ? header->file : "<unknown>",
				header->line,
				header->function ? header->function : "<unknown>");
		}
	}

	void SetTraceHooks(const TraceHooks* hooks) noexcept
	{
		GTraceHooks.store(hooks, std::memory_order_release);
	}

	void SetOutOfMemoryHandler(const OutOfMemoryHandler handler, void* context) noexcept
	{
		GOutOfMemoryContext.store(context, std::memory_order_release);
		GOutOfMemoryHandler.store(handler, std::memory_order_release);
	}

	void ReportOutOfMemory(
		const char* reason,
		const size_t size,
		const size_t alignment,
		const Tag tag,
		const std::source_location location) noexcept
	{
		const OutOfMemoryInfo info{
			.reason = reason,
			.size = size,
			.alignment = alignment,
			.tag = tag,
			.file = location.file_name(),
			.function = location.function_name(),
			.line = location.line(),
		};

		if (const OutOfMemoryHandler handler{
			GOutOfMemoryHandler.load(std::memory_order_acquire) })
		{
			handler(info, GOutOfMemoryContext.load(std::memory_order_acquire));
		}

		char line[1024]{};
		const int lineLength{ std::snprintf(
			line,
			sizeof(line),
			"[Memory][OutOfMemory] %s: size=%zu, alignment=%zu, tag=%u at %s(%u) in %s\n",
			info.reason ? info.reason : "<unknown>",
			info.size,
			info.alignment,
			static_cast<unsigned int>(info.tag),
			info.file ? info.file : "<unknown>",
			info.line,
			info.function ? info.function : "<unknown>") };
		if (lineLength > 0)
		{
			const size_t length{
				(std::min)(static_cast<size_t>(lineLength), sizeof(line) - 1) };
			PlatformMisc::LowLevelOutputDebugString(
				std::u8string_view{ reinterpret_cast<const char8_t*>(line), length });
		}
	}
}
