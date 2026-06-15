#pragma once

#include <ZnCore/Memory/Memory.h>

#include <cstddef>

namespace zen::Memory::Backend
{
	[[nodiscard]] void* Allocate(size_t size) noexcept;
	void Deallocate(void* pointer) noexcept;
	[[nodiscard]] AllocatorBackend GetKind() noexcept;
}
