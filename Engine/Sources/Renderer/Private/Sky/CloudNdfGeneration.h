#pragma once

#include <cstdint>

namespace zen
{
    struct CloudNdfUpdate final
    {
        bool generate;
        uint32_t target;
        uint32_t read;
    };

    // A completed lighting cycle publishes its NDF even when inputs are unchanged.
    // Mid-cycle regeneration must never overwrite the NDF being baked or displayed.
    inline CloudNdfUpdate PlanCloudNdfUpdate(bool inputsChanged, bool generated, bool gridOn,
        uint32_t cursor, uint32_t slices, uint32_t resolution,
        uint32_t read, uint32_t latest, uint32_t bakingNdf) noexcept
    {
        const bool generate = inputsChanged && !(generated && gridOn && cursor != 0);
        const uint32_t target = generate ? ((gridOn && generated) ? 1u - read : read) : latest;
        if (!gridOn)
        {
            read = target;
        }
        else if (cursor + slices >= resolution)
        {
            read = cursor == 0 ? target : bakingNdf;
        }
        return { generate, target, read };
    }
}
