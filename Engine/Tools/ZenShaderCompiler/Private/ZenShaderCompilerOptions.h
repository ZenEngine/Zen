#pragma once

#include <cstdint>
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

	/**
	* シェーダの最適化レベル(DXC / clang の -O に合わせた名前)。製品は常に O3。
	* 最適化を切る(O0)のはシェーダのデバッグ用途だけで、構成(Debug / Profile)では分けない。
	*/
	enum class ShaderOptimization : uint8_t
	{
		O0,
		O1,
		O2,
		O3,
	};

	/** 今はコンパイラ全体で固定。切り替えが要るときは CLI 引数にして、ビルドキャッシュの鍵(ShaderBuildHash)に含める。 */
	inline constexpr ShaderOptimization kShaderOptimization{ ShaderOptimization::O3 };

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
