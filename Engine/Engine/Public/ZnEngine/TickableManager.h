#pragma once
#include <cstdint>

namespace zen
{
    struct TickFunction
    {
        uint8_t startWithTickEnabled : 1 = 1;
        uint8_t runOnAnyThread : 1 = 0;
        float tickInterval = 0.0f;
    };

    class TickTaskManager final
    {
    public:

    private:

    };
}