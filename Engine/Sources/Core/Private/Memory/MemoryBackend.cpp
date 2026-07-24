#include "MemoryBackend.h"
#include <ZnCore/Memory/Memory.h>

#include <ZnCore/BuildConfig.h>

#if ZEN_MEMORY_BACKEND_MIMALLOC
	#include <mimalloc.h>
#else
	#include <cstdlib>
#endif

namespace zen::Memory::Backend
{
	void* Allocate(const size_t size) noexcept
	{
#if ZEN_MEMORY_BACKEND_MIMALLOC
		return mi_malloc(size);
#else
		return std::malloc(size);
#endif
	}

	void Deallocate(void* pointer) noexcept
	{
#if ZEN_MEMORY_BACKEND_MIMALLOC
		mi_free(pointer);
#else
		std::free(pointer);
#endif
	}

	AllocatorBackend GetKind() noexcept
	{
#if ZEN_MEMORY_BACKEND_MIMALLOC
		return AllocatorBackend::Mimalloc;
#else
		return AllocatorBackend::System;
#endif
	}
}
