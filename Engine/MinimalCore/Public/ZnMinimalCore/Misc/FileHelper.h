#pragma once
#include <vector>
#include <cstddef>

namespace zen
{
	namespace FileHelper
	{
		[[nodiscard]]
		bool ReadAllBytes(const char8_t* filePath, std::vector<std::byte>& outData);
	}
}