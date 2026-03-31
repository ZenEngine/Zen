#pragma once
#include <ZnMinimalCore/Platform.h>
#include <cstdint>
#include <cstddef>

#define ZEN_VECTOR_ALIGNMENT 16

namespace zen
{
	struct Forceinit_t final
	{
		explicit Forceinit_t() = default;
	};
	inline constexpr Forceinit_t forceinit{};
}