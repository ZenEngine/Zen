#pragma once
#include <ZnMinimalCore/StringView.h>
#include <vector>
#include <cstdint>

namespace zen
{
    namespace FileHelper
    {
        void ReadFileAsBytes(const char8_t* filename, std::vector<std::byte>& outResult);
    };
}