#pragma once
#include <cstdint>

namespace zen
{
    enum class LogLevel : std::uint8_t
    {
        Trace = 0,
        Debug,
        Info,
        Warning,
        Error,
        Critical,
        Off,
    };
}