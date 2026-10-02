#include "MemoryBackend.h"


#if ZEN_MEMORY_BACKEND_MIMALLOC
	#include <ZnCore/Misc/ThirdPartyWarnings.h>
	ZEN_THIRD_PARTY_INCLUDES_START
	#include <mimalloc.h>
	ZEN_THIRD_PARTY_INCLUDES_END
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
