#include "ShaderBinaryWriter.h"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace zen::shader_compiler
{
	namespace
	{
		inline constexpr uint32_t ShaderBinaryMagic = 0x4448535Au; // ZSHD
		inline constexpr uint32_t ShaderBinaryVersion = 1;
		inline constexpr uint32_t ShaderBinaryFlags = 0;

		struct ShaderBinaryHeader final
		{
			uint32_t magic{ ShaderBinaryMagic };
			uint32_t version{ ShaderBinaryVersion };
			uint32_t flags{ ShaderBinaryFlags };
			uint32_t reserved{ 0 };
			uint64_t reflectionJsonSize{ 0 };
			uint64_t bytecodeSize{ 0 };
		};

		[[nodiscard]] bool ReadBinaryFile(const std::string& path, std::string& outData)
		{
			std::ifstream file{ path, std::ios::binary };
			if (!file)
			{
				std::cerr << "[error] Failed to open input file: " << path << "\n";
				return false;
			}

			outData.assign(
				std::istreambuf_iterator<char>{ file },
				std::istreambuf_iterator<char>{});
			return true;
		}
	}

	bool WriteShaderBinary(
		const std::string& outputPath,
		const std::string& reflectionPath,
		const std::string& bytecodePath)
	{
		std::string reflectionJson{};
		std::string bytecode{};
		if (!ReadBinaryFile(reflectionPath, reflectionJson)
			|| !ReadBinaryFile(bytecodePath, bytecode))
		{
			return false;
		}

		ShaderBinaryHeader header{};
		header.reflectionJsonSize = static_cast<uint64_t>(reflectionJson.size());
		header.bytecodeSize = static_cast<uint64_t>(bytecode.size());

		std::ofstream output{ outputPath, std::ios::binary | std::ios::trunc };
		if (!output)
		{
			std::cerr << "[error] Failed to open output file: " << outputPath << "\n";
			return false;
		}

		output.write(reinterpret_cast<const char*>(&header), sizeof(header));
		output.write(reflectionJson.data(), static_cast<std::streamsize>(reflectionJson.size()));
		output.write(bytecode.data(), static_cast<std::streamsize>(bytecode.size()));
		if (!output)
		{
			std::cerr << "[error] Failed to write shader binary: " << outputPath << "\n";
			return false;
		}

		std::cout << "[done] Packaged " << outputPath << "\n";
		return true;
	}
}
