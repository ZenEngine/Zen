#pragma once
#include <ZnMinimalCore/StringView.h>
#include <vector>
#include <cstdint>

namespace zen
{
    namespace FileHelper
    {
        void ReadFileAsBytes(StringView filename, std::vector<std::byte>& outResult);
    };
}