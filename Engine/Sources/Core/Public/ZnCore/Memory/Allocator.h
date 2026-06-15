#pragma once

#include <cstddef>
#include <new>

namespace zen
{
	struct HeapAllocator final
	{
		[[nodiscard]] static void* Allocate(
			const size_t size,
			const size_t alignment)
		{
			return ::operator new(size, std::align_val_t{ alignment });
		}

		static void Deallocate(
			void* pointer,
			const size_t alignment) noexcept
		{
			if (pointer)
			{
				::operator delete(pointer, std::align_val_t{ alignment });
			}
		}
	};
}
