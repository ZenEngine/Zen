#pragma once
#include <vector>
#include <cstddef>
#include <span>

namespace zen
{
	namespace FileHelper
	{
		[[nodiscard]]
		bool ReadAllBytes(const char8_t* filePath, std::vector<std::byte>& outData);
		bool WriteAllBytes(const char8_t* filePath, std::span<const std::byte> dataToWrite);
	}
}