#include <ZnMinimalCore/Misc/FileHelper.h>

#include <filesystem> // for std::filesystem::path (C++17〜)
#include <fstream>

namespace zen
{
	namespace FileHelper
	{
		bool ReadAllBytes(const char8_t* filePath, std::vector<std::byte>& outData)
		{
			std::filesystem::path path = std::filesystem::u8path(filePath);
			std::ifstream file(path, std::ios::binary | std::ios::ate);

			std::streamsize size = file.tellg();
			file.seekg(0, std::ios::beg);

			outData.resize(static_cast<size_t>(size));
			file.read(reinterpret_cast<char*>(outData.data()), size);

			return true;
		}
	}
}

