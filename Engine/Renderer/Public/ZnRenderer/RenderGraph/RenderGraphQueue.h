#pragma once

#include <cstdint>

namespace Zen
{
    // Queue type for pass execution
    enum class QueueType : uint8_t
    {
        Graphics,           // Graphics and compute operations
        Compute,            // Async compute queue
        Copy,               // Transfer/copy queue
    };

    // Async compute flags
    enum class AsyncComputeFlags : uint32_t
    {
        None = 0,
        PreferAsync = 1 << 0,      // Prefer async compute if available
        RequireAsync = 1 << 1,     // Require async compute (fail if not available)
        AllowGraphicsQueue = 1 << 2, // Fallback to graphics queue if async not available
    };

    inline AsyncComputeFlags operator|(AsyncComputeFlags a, AsyncComputeFlags b)
    {
        return static_cast<AsyncComputeFlags>(
            static_cast<uint32_t>(a) | static_cast<uint32_t>(b)
        );
    }

    inline AsyncComputeFlags operator&(AsyncComputeFlags a, AsyncComputeFlags b)
    {
        return static_cast<AsyncComputeFlags>(
            static_cast<uint32_t>(a) & static_cast<uint32_t>(b)
        );
    }

} // namespace Zen
