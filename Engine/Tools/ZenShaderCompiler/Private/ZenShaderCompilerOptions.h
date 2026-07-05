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
		std::vector<std::string> searchPaths; // import 解決の追加検索パス(ソースルート等)
	};

	struct CompileOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		std::vector<std::string> defines;
		std::vector<std::string> searchPaths;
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
		std::vector<std::string> searchPaths;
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
		std::vector<std::string> searchPaths; // --search-path。サブフォルダのモジュール(import A.B.C)解決用
	};
}
