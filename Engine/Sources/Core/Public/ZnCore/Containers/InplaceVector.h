#pragma once
#include <vector>

namespace zen
{
    template<typename T, std::size_t N>
    using InplaceVector = std::vector<T>;
}