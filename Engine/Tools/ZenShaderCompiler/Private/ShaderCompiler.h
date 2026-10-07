#pragma once

#include "ZenShaderCompilerOptions.h"

#include <slang-com-ptr.h>
#include <slang.h>

#include <vector>

namespace zen::shader_compiler
{
	struct ShaderProgram final
	{
		Slang::ComPtr<slang::IGlobalSession> globalSession{};
		Slang::ComPtr<slang::ISession> session{};
		Slang::ComPtr<slang::IModule> module{};
		Slang::ComPtr<slang::IEntryPoint> entryPoint{};
		Slang::ComPtr<slang::IComponentType> program{};
		Slang::ComPtr<slang::IComponentType> linkedProgram{};
		slang::ProgramLayout* layout{};
	};

	[[nodiscard]] bool BuildShaderProgram(
		const std::string& inputPath,
		const std::string& entryPoint,
		const std::string& profile,
		BytecodeFormat format,
		ShaderOptimization optimization,
		const std::vector<std::string>& defines,
		const std::vector<std::string>& searchPaths,
		ShaderProgram& outProgram);

	[[nodiscard]] bool GetEntryPointCode(
		slang::IComponentType* linkedProgram,
		Slang::ComPtr<slang::IBlob>& outCode);

	void PrintDiagnostics(slang::IBlob* diagnostics);
}
