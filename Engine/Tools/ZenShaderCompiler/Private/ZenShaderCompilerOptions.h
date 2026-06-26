#pragma once

#include <string>
#include <vector>

namespace zen::shader_compiler
{
	enum class BytecodeFormat
	{
		Dxil,
		Spirv,
		Hlsl,
	};

	struct GenerateOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string namespaceName;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		std::vector<std::string> defines;
	};

	struct CompileOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		std::vector<std::string> defines;
	};

	struct ReflectOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		std::string bytecodeFileName;
		std::vector<std::string> defines;
	};

	struct CompilerOptions
	{
		std::string inputPath;
		std::string headerOutputPath;
		std::string reflectionOutputPath;
		std::string bytecodeOutputPath;
		std::string shaderBinaryOutputPath;
		std::string entryPoint;
		std::string namespaceName;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		std::vector<std::string> defines;
	};
}
