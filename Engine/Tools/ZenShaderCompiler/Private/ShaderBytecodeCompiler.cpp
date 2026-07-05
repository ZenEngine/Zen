#include "ShaderBytecodeCompiler.h"

#include "ShaderCompiler.h"

#include <fstream>
#include <iostream>

namespace zen::shader_compiler
{
	namespace
	{
		[[nodiscard]] bool WriteBinaryFile(const std::string& path, slang::IBlob* blob)
		{
			if (blob == nullptr)
			{
				return false;
			}

			std::ofstream ofs(path, std::ios::out | std::ios::binary);
			if (!ofs)
			{
				std::cerr << "[error] Failed to open output file: " << path << "\n";
				return false;
			}

			ofs.write(
				static_cast<const char*>(blob->getBufferPointer()),
				static_cast<std::streamsize>(blob->getBufferSize()));
			return true;
		}
	}

	bool CompileBytecode(const CompileOptions& opts)
	{
		if (opts.entryPoint.empty())
		{
			std::cerr << "[error] compile requires --entry <name>.\n";
			return false;
		}

		ShaderProgram program{};
		if (!BuildShaderProgram(opts.inputPath, opts.entryPoint, opts.profile, opts.format, opts.defines, opts.searchPaths, program))
		{
			return false;
		}

		Slang::ComPtr<slang::IBlob> code{};
		if (!GetEntryPointCode(program.linkedProgram, code))
		{
			return false;
		}

		const bool result{ WriteBinaryFile(opts.outputPath, code) };
		if (result)
		{
			std::cout << "[done] Compiled " << opts.outputPath << "\n";
		}
		return result;
	}
}
