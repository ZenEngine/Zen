#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Memory/FrameTempAllocator.h>

#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Math/MathUtility.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <limits>
#include <new>
#include <source_location>
#include <string_view>

namespace zen
{
	namespace
	{
		struct FrameTempPage final
		{
			FrameTempPage* next;
			std::byte* data;
			size_t capacity;
			size_t offset;
		};

		[[nodiscard]] size_t NormalizeAlignment(size_t alignment) noexcept
		{
			if (alignment == 0)
			{
				return 1;
			}
			if (Math::IsPowerOfTwo(alignment))
			{
				return alignment;
			}

			size_t normalized{ 1 };
			while (normalized < alignment
				&& normalized <= (std::numeric_limits<size_t>::max)() / 2)
			{
				normalized *= 2;
			}
			return normalized;
		}

		void ReportFrameTempAllocationFailure(
			const char* reason,
			const size_t size,
			const size_t alignment,
			const size_t reservedBytes,
			const size_t usedBytes,
			const size_t pageCount,
			const std::source_location location = std::source_location::current()) noexcept
		{
			Memory::ReportOutOfMemory(
				reason,
				size,
				alignment,
				Memory::Tag::Containers,
				location);
			char line[512]{};
			const int32_t lineLength{ static_cast<int32_t>(std::snprintf(
				line,
				sizeof(line),
				"[Memory][FrameTempAllocator] reserved=%zu, used=%zu, pages=%zu while handling %s: size=%zu, alignment=%zu\n",
				reservedBytes,
				usedBytes,
				pageCount,
				reason,
				size,
				alignment)) };
			if (lineLength > 0)
			{
				const size_t length{
					(std::min)(static_cast<size_t>(lineLength), sizeof(line) - 1) };
				PlatformMisc::LowLevelOutputDebugString(
					std::u8string_view{ reinterpret_cast<const char8_t*>(line), length });
			}
		}

		class FrameTempArena final
		{
		public:
			~FrameTempArena()
			{
				FrameTempPage* page{ _head };
				while (page)
				{
					FrameTempPage* const next{ page->next };
					Memory::Deallocate(page);
					page = next;
				}
			}

			[[nodiscard]] void* Allocate(
				size_t size,
				size_t alignment,
				const uint64_t generation)
			{
				SynchronizeGeneration(generation);
				size = (std::max)(size, size_t{ 1 });
				alignment = NormalizeAlignment(alignment);
				if (size > (std::numeric_limits<size_t>::max)() - alignment)
				{
					ReportFrameTempAllocationFailure(
						"allocation size overflow",
						size,
						alignment,
						_reservedBytes,
						_usedBytes,
						_pageCount);
					std::terminate();
				}

				FrameTempPage* page{ _current ? _current : _head };
				while (page)
				{
					if (void* pointer = TryAllocate(*page, size, alignment))
					{
						_current = page;
						_usedBytes += size;
						return pointer;
					}
					page = page->next;
				}

				const size_t requiredCapacity{ size + alignment - 1 };
				const size_t pageCapacity{
					(std::max)(FrameTempAllocator::DefaultPageSize, requiredCapacity) };
				FrameTempPage* const newPage{ CreatePage(pageCapacity, alignment) };
				if (_tail)
				{
					_tail->next = newPage;
				}
				else
				{
					_head = newPage;
				}
				_tail = newPage;
				_current = newPage;
				_reservedBytes += pageCapacity;
				++_pageCount;

				void* const pointer{ TryAllocate(*newPage, size, alignment) };
				if (!pointer)
				{
					ReportFrameTempAllocationFailure(
						"failed to allocate from a newly-created page",
						size,
						alignment,
						_reservedBytes,
						_usedBytes,
						_pageCount);
					std::terminate();
				}
				_usedBytes += size;
				return pointer;
			}

			void Reset(const uint64_t generation) noexcept
			{
				for (FrameTempPage* page = _head; page; page = page->next)
				{
					page->offset = 0;
				}
				_current = _head;
				_usedBytes = 0;
				_generation = generation;
			}

			[[nodiscard]] size_t GetUsedBytes(const uint64_t generation) noexcept
			{
				SynchronizeGeneration(generation);
				return _usedBytes;
			}

			[[nodiscard]] size_t GetReservedBytes(const uint64_t generation) noexcept
			{
				SynchronizeGeneration(generation);
				return _reservedBytes;
			}

			[[nodiscard]] size_t GetPageCount(const uint64_t generation) noexcept
			{
				SynchronizeGeneration(generation);
				return _pageCount;
			}

		private:
			void SynchronizeGeneration(const uint64_t generation) noexcept
			{
				if (_generation != generation)
				{
					Reset(generation);
				}
			}

			[[nodiscard]] static void* TryAllocate(
				FrameTempPage& page,
				const size_t size,
				const size_t alignment) noexcept
			{
				const uintptr_t begin{ reinterpret_cast<uintptr_t>(page.data) };
				const uintptr_t aligned{ Math::AlignUp(begin + page.offset, alignment) };
				const size_t alignedOffset{ static_cast<size_t>(aligned - begin) };
				if (alignedOffset > page.capacity || size > page.capacity - alignedOffset)
				{
					return nullptr;
				}
				page.offset = alignedOffset + size;
				return reinterpret_cast<void*>(aligned);
			}

			[[nodiscard]] static FrameTempPage* CreatePage(
				const size_t capacity,
				const size_t alignment)
			{
				if (capacity > (std::numeric_limits<size_t>::max)()
					- sizeof(FrameTempPage) - alignment)
				{
					ReportFrameTempAllocationFailure(
						"page allocation size overflow",
						capacity,
						alignment,
						0,
						0,
						0);
					std::terminate();
				}

				const size_t allocationSize{
					sizeof(FrameTempPage) + capacity + alignment - 1 };
				void* const allocation{
					Memory::Allocate(
						allocationSize,
						alignof(FrameTempPage),
						Memory::Tag::Containers) };
				if (!allocation)
				{
					ReportFrameTempAllocationFailure(
						"backing memory allocation failed",
						capacity,
						alignment,
						0,
						0,
						0);
					std::terminate();
				}

				FrameTempPage* const page{
					::new (allocation) FrameTempPage{} };
				const uintptr_t dataBegin{
					reinterpret_cast<uintptr_t>(allocation) + sizeof(FrameTempPage) };
				page->data = reinterpret_cast<std::byte*>(Math::AlignUp(dataBegin, alignment));
				page->capacity = capacity;
				return page;
			}

			FrameTempPage* _head{ nullptr };
			FrameTempPage* _tail{ nullptr };
			FrameTempPage* _current{ nullptr };
			size_t _usedBytes{ 0 };
			size_t _reservedBytes{ 0 };
			size_t _pageCount{ 0 };
			uint64_t _generation{ 0 };
		};

		std::atomic<uint64_t> GFrameGeneration{ 1 };
		thread_local FrameTempArena GFrameTempArena{};

		[[nodiscard]] uint64_t CurrentGeneration() noexcept
		{
			return GFrameGeneration.load(std::memory_order_acquire);
		}
	}

	void* FrameTempAllocator::Allocate(
		const size_t size,
		const size_t alignment)
	{
		return GFrameTempArena.Allocate(size, alignment, CurrentGeneration());
	}

	void FrameTempAllocator::Deallocate(void*, size_t) noexcept
	{
	}

	void FrameTempAllocator::Reset() noexcept
	{
		const uint64_t generation{
			GFrameGeneration.fetch_add(1, std::memory_order_acq_rel) + 1 };
		GFrameTempArena.Reset(generation);
	}

	void FrameTempAllocator::ResetCurrentThread() noexcept
	{
		GFrameTempArena.Reset(CurrentGeneration());
	}

	size_t FrameTempAllocator::GetUsedBytes() noexcept
	{
		return GFrameTempArena.GetUsedBytes(CurrentGeneration());
	}

	size_t FrameTempAllocator::GetReservedBytes() noexcept
	{
		return GFrameTempArena.GetReservedBytes(CurrentGeneration());
	}

	size_t FrameTempAllocator::GetPageCount() noexcept
	{
		return GFrameTempArena.GetPageCount(CurrentGeneration());
	}

	uint64_t FrameTempAllocator::GetFrameGeneration() noexcept
	{
		return CurrentGeneration();
	}
}
