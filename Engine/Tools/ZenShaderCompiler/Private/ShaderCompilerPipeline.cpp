#include "ShaderCompilerPipeline.h"

#include "HeaderGenerator.h"
#include "ReflectionManifestGenerator.h"
#include "ShaderBinaryWriter.h"
#include "ShaderBytecodeCompiler.h"

#include <filesystem>
#include <iostream>

namespace zen::shader_compiler
{
	namespace
	{
		[[nodiscard]] bool EnsureOutputFileDirectory(const std::string& outputPath)
		{
			if (outputPath.empty())
			{
				return true;
			}

			const std::filesystem::path outputDir{ std::filesystem::path(outputPath).parent_path() };
			if (outputDir.empty() || std::filesystem::exists(outputDir))
			{
				return true;
			}

			std::error_code ec{};
			std::filesystem::create_directories(outputDir, ec);
			if (ec)
			{
				std::cerr << "[error] Failed to create output directory: " << outputDir << "\n";
				return false;
			}
			return true;
		}
	}

	CompilerExitCode CompileShaderArtifacts(const CompilerOptions& opts)
	{
		if (opts.entryPoint.empty())
		{
			std::cerr << "[error] Zen-ShaderCompiler requires --entry <name> because bytecode generation needs a single entry point.\n";
			return CompilerExitCode::Error;
		}
		if (opts.headerOutputPath.empty()
			|| opts.reflectionOutputPath.empty()
			|| opts.bytecodeOutputPath.empty())
		{
			std::cerr << "[error] Zen-ShaderCompiler requires --out-header, --out-reflection, and --out-bytecode.\n";
			return CompilerExitCode::Error;
		}
		if (!EnsureOutputFileDirectory(opts.headerOutputPath)
			|| !EnsureOutputFileDirectory(opts.reflectionOutputPath)
			|| !EnsureOutputFileDirectory(opts.bytecodeOutputPath)
			|| (!opts.shaderBinaryOutputPath.empty() && !EnsureOutputFileDirectory(opts.shaderBinaryOutputPath)))
		{
			return CompilerExitCode::Error;
		}

		GenerateOptions headerOptions{};
		headerOptions.inputPath = opts.inputPath;
		headerOptions.outputPath = opts.headerOutputPath;
		headerOptions.entryPoint = opts.entryPoint;
		headerOptions.namespaceName = opts.namespaceName;
		headerOptions.profile = opts.profile;
		headerOptions.format = opts.format;
		headerOptions.optimization = opts.optimization;
		headerOptions.defines = opts.defines;
		headerOptions.searchPaths = opts.searchPaths;

		ReflectOptions reflectOptions{};
		reflectOptions.inputPath = opts.inputPath;
		reflectOptions.outputPath = opts.reflectionOutputPath;
		reflectOptions.entryPoint = opts.entryPoint;
		reflectOptions.profile = opts.profile;
		reflectOptions.format = opts.format;
		reflectOptions.optimization = opts.optimization;
		reflectOptions.bytecodeFileName = std::filesystem::path(opts.bytecodeOutputPath).filename().string();
		reflectOptions.defines = opts.defines;
		reflectOptions.searchPaths = opts.searchPaths;

		CompileOptions compileOptions{};
		compileOptions.inputPath = opts.inputPath;
		compileOptions.outputPath = opts.bytecodeOutputPath;
		compileOptions.entryPoint = opts.entryPoint;
		compileOptions.profile = opts.profile;
		compileOptions.format = opts.format;
		compileOptions.optimization = opts.optimization;
		compileOptions.defines = opts.defines;
		compileOptions.searchPaths = opts.searchPaths;

		if (!GenerateHeader(headerOptions))
		{
			return CompilerExitCode::Error;
		}
		if (!GenerateReflectionManifest(reflectOptions))
		{
			return CompilerExitCode::Error;
		}
		if (const CompilerExitCode compiled{ CompileBytecode(compileOptions) }; compiled != CompilerExitCode::Success)
		{
			return compiled;
		}
		if (!opts.shaderBinaryOutputPath.empty()
			&& !WriteShaderBinary(
				opts.shaderBinaryOutputPath,
				opts.reflectionOutputPath,
				opts.bytecodeOutputPath))
		{
			return CompilerExitCode::Error;
		}

		std::cout << "[done] Compiled shader artifacts for " << opts.inputPath << "\n";
		return CompilerExitCode::Success;
	}
}
