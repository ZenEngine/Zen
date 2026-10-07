#include "DxilNonUniformCheck.h"
#include "ShaderCompilerPipeline.h"

#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#define CXXOPTS_NO_EXCEPTIONS
#define CXXOPTS_NO_RTTI
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <cxxopts/cxxopts.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace
{
	enum class ParseResult
	{
		Success,
		ShowedHelp,
		Error,
		CheckDisassembly, // --check-disassembly(検査だけ)
	};

	[[nodiscard]] bool IsHelpArg(const std::string& arg)
	{
		return arg == "--help" || arg == "-h";
	}

	[[nodiscard]] cxxopts::Options CreateCompilerOptions(const char* programName)
	{
		const std::string commandName{ programName != nullptr ? programName : "ZenShaderCompiler" };
		cxxopts::Options options{ commandName, "Compile shader artifacts from one Slang source." };
		options.custom_help("[options]");
		options.add_options()
			("input", "Input shader path.", cxxopts::value<std::string>(), "path")
			("out-header", "Generated C++ header output path.", cxxopts::value<std::string>(), "path")
			("out-reflection", "Reflection manifest output path.", cxxopts::value<std::string>(), "path")
			("out-bytecode", "Bytecode output path.", cxxopts::value<std::string>(), "path")
			("out-shaderbin", "Runtime shader binary output path.", cxxopts::value<std::string>(), "path")
			("entry", "Entry point name.", cxxopts::value<std::string>(), "name")
			("namespace", "C++ namespace for generated header.", cxxopts::value<std::string>(), "name")
			("profile", "Slang profile. Default: sm_6_6.", cxxopts::value<std::string>(), "name")
			("format", "Bytecode format: dxil, spirv, hlsl. Default: dxil.", cxxopts::value<std::string>(), "name")
			("optimization", "Optimization level O0..O3 (Slang/DXC -O). Default: O3. ZenShaderBuild passes the entry's"
				" `// zen-shader-optimization:` directive.", cxxopts::value<std::string>(), "level")
			("check-disassembly", "Only run the nonuniform consistency check on a DXIL disassembly text file"
				" (exit 0 = consistent, 3 = mixed). For tests.", cxxopts::value<std::string>(), "path")
			("D,define", "Preprocessor define passed to Slang. Use NAME or NAME=VALUE.", cxxopts::value<std::vector<std::string>>(), "define")
			("search-path", "Additional import search path (repeatable). e.g. shader source root.", cxxopts::value<std::vector<std::string>>(), "dir")
			("h,help", "Show this help.");
		return options;
	}

	void PrintUsage(const char* programName)
	{
		const char* const safeProgramName{ programName != nullptr ? programName : "ZenShaderCompiler" };
		std::cout << "Usage:\n";
		std::cout << "  " << safeProgramName << " [options]\n";
		std::cout << "  " << safeProgramName << " @response-file\n\n";
		std::cout << CreateCompilerOptions(safeProgramName).help();
	}

	[[nodiscard]] bool TokenizeResponseFile(
		const std::string& content,
		const std::string& responsePath,
		std::vector<std::string>& outArgs)
	{
		std::string token;
		bool inQuote{ false };
		bool escaping{ false };
		bool inComment{ false };
		uint32_t line{ 1 };

		const auto flushToken = [&token, &outArgs]()
		{
			if (!token.empty())
			{
				outArgs.push_back(token);
				token.clear();
			}
		};

		for (size_t index{ 0 }; index < content.size(); ++index)
		{
			const char c{ content[index] };
			if (inComment)
			{
				if (c == '\n')
				{
					inComment = false;
					++line;
				}
				continue;
			}

			if (escaping)
			{
				token.push_back(c);
				escaping = false;
				continue;
			}

			if (c == '\\' && inQuote && index + 1 < content.size())
			{
				const char next{ content[index + 1] };
				if (next == '"' || next == '\\')
				{
					escaping = true;
					continue;
				}
			}

			if (c == '"')
			{
				inQuote = !inQuote;
				continue;
			}

			if (!inQuote && c == '#')
			{
				flushToken();
				inComment = true;
				continue;
			}

			if (!inQuote && (c == ' ' || c == '\t' || c == '\r' || c == '\n'))
			{
				if (c == '\n')
				{
					++line;
				}
				flushToken();
				continue;
			}

			token.push_back(c);
		}

		if (escaping)
		{
			token.push_back('\\');
		}
		if (inQuote)
		{
			std::cerr << "[error] Unterminated quote in response file: " << responsePath << ":" << line << "\n";
			return false;
		}

		flushToken();
		return true;
	}

	[[nodiscard]] bool ReadResponseFile(
		const std::string& responsePath,
		std::vector<std::string>& outArgs)
	{
		std::ifstream file{ responsePath, std::ios::binary };
		if (!file)
		{
			std::cerr << "[error] Failed to open response file: " << responsePath << "\n";
			return false;
		}

		const std::string content
		{
			std::istreambuf_iterator<char>{ file },
			std::istreambuf_iterator<char>{}
		};
		if (content.size() >= 3
			&& static_cast<unsigned char>(content[0]) == 0xEF
			&& static_cast<unsigned char>(content[1]) == 0xBB
			&& static_cast<unsigned char>(content[2]) == 0xBF)
		{
			return TokenizeResponseFile(content.substr(3), responsePath, outArgs);
		}
		return TokenizeResponseFile(content, responsePath, outArgs);
	}

	[[nodiscard]] bool ExpandResponseFiles(
		const std::vector<std::string>& inputArgs,
		std::vector<std::string>& outArgs,
		const uint32_t depth = 0)
	{
		if (depth > 8)
		{
			std::cerr << "[error] Response file nesting is too deep.\n";
			return false;
		}

		for (const std::string& arg : inputArgs)
		{
			if (arg.size() >= 2 && arg[0] == '@')
			{
				if (arg[1] == '@')
				{
					outArgs.push_back(arg.substr(1));
					continue;
				}

				std::vector<std::string> responseArgs;
				if (!ReadResponseFile(arg.substr(1), responseArgs)
					|| !ExpandResponseFiles(responseArgs, outArgs, depth + 1))
				{
					return false;
				}
				continue;
			}

			outArgs.push_back(arg);
		}

		return true;
	}

	[[nodiscard]] bool ParseBytecodeFormat(
		const std::string& value,
		zen::shader_compiler::BytecodeFormat& outFormat)
	{
		std::string lowerValue{ value };
		for (char& c : lowerValue)
		{
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}

		if (lowerValue == "dxil")
		{
			outFormat = zen::shader_compiler::BytecodeFormat::Dxil;
			return true;
		}
		if (lowerValue == "spirv")
		{
			outFormat = zen::shader_compiler::BytecodeFormat::Spirv;
			return true;
		}
		if (lowerValue == "hlsl")
		{
			outFormat = zen::shader_compiler::BytecodeFormat::Hlsl;
			return true;
		}
		return false;
	}

	[[nodiscard]] ParseResult ParseCompilerInvocation(
		const int argc,
		char** argv,
		zen::shader_compiler::CompilerOptions& opts,
		std::string& checkDisassemblyPath)
	{
		if (argc >= 2 && IsHelpArg(argv[1]))
		{
			PrintUsage(argv[0]);
			return ParseResult::ShowedHelp;
		}
		if (argc >= 2 && std::string{ argv[1] } == "build")
		{
			std::cerr << "[error] Zen-ShaderCompiler does not accept a build subcommand. Pass compiler options directly.\n";
			return ParseResult::Error;
		}

		cxxopts::Options compilerOptions{ CreateCompilerOptions(argv[0]) };
		std::vector<const char*> compilerArgv;
		compilerArgv.reserve(static_cast<size_t>(argc));
		compilerArgv.push_back(argv[0]);
		for (int32_t i{ 1 }; i < argc; ++i)
		{
			compilerArgv.push_back(argv[i]);
		}

		const cxxopts::ParseResult parseResult{ compilerOptions.parse(static_cast<int>(compilerArgv.size()), compilerArgv.data()) };
		if (parseResult.count("help") > 0)
		{
			std::cout << compilerOptions.help();
			return ParseResult::ShowedHelp;
		}
		if (parseResult.count("entry") > 0)
		{
			opts.entryPoint = parseResult["entry"].as<std::string>();
		}
		if (parseResult.count("namespace") > 0)
		{
			opts.namespaceName = parseResult["namespace"].as<std::string>();
		}
		if (parseResult.count("profile") > 0)
		{
			opts.profile = parseResult["profile"].as<std::string>();
		}
		if (parseResult.count("format") > 0)
		{
			const std::string value{ parseResult["format"].as<std::string>() };
			if (!ParseBytecodeFormat(value, opts.format))
			{
				std::cerr << "[error] Unknown bytecode format: " << value << "\n";
				return ParseResult::Error;
			}
		}
		if (parseResult.count("optimization") > 0)
		{
			const std::string value{ parseResult["optimization"].as<std::string>() };
			if (!zen::shader_compiler::TryParseShaderOptimization(value, opts.optimization))
			{
				// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
				std::cerr << "[error] Unknown optimization level (expected O0..O3): " << value << "\n";
				return ParseResult::Error;
			}
		}
		if (parseResult.count("check-disassembly") > 0)
		{
			checkDisassemblyPath = parseResult["check-disassembly"].as<std::string>();
			return ParseResult::CheckDisassembly;
		}
		if (parseResult.count("define") > 0)
		{
			opts.defines = parseResult["define"].as<std::vector<std::string>>();
		}
		if (parseResult.count("search-path") > 0)
		{
			opts.searchPaths = parseResult["search-path"].as<std::vector<std::string>>();
		}
		if (parseResult.count("input") > 0)
		{
			opts.inputPath = parseResult["input"].as<std::string>();
		}
		if (parseResult.count("out-header") > 0)
		{
			opts.headerOutputPath = parseResult["out-header"].as<std::string>();
		}
		if (parseResult.count("out-reflection") > 0)
		{
			opts.reflectionOutputPath = parseResult["out-reflection"].as<std::string>();
		}
		if (parseResult.count("out-bytecode") > 0)
		{
			opts.bytecodeOutputPath = parseResult["out-bytecode"].as<std::string>();
		}
		if (parseResult.count("out-shaderbin") > 0)
		{
			opts.shaderBinaryOutputPath = parseResult["out-shaderbin"].as<std::string>();
		}

		if (opts.inputPath.empty())
		{
			std::cerr << "[error] Zen-ShaderCompiler requires --input <path>.\n";
			return ParseResult::Error;
		}
		if (!std::filesystem::exists(opts.inputPath))
		{
			std::cerr << "[error] Input file not found: " << opts.inputPath << "\n";
			return ParseResult::Error;
		}
		return ParseResult::Success;
	}
}

int main(int argc, char** argv)
{
	std::vector<std::string> rawArgs;
	rawArgs.reserve(static_cast<size_t>(argc));
	for (int i{ 0 }; i < argc; ++i)
	{
		rawArgs.emplace_back(argv[i]);
	}

	std::vector<std::string> expandedArgs;
	expandedArgs.reserve(rawArgs.size());
	if (!rawArgs.empty())
	{
		expandedArgs.push_back(rawArgs.front());
		std::vector<std::string> argsWithoutProgram{ rawArgs.begin() + 1, rawArgs.end() };
		if (!ExpandResponseFiles(argsWithoutProgram, expandedArgs))
		{
			return 1;
		}
	}

	std::vector<char*> expandedArgv;
	expandedArgv.reserve(expandedArgs.size());
	for (std::string& arg : expandedArgs)
	{
		expandedArgv.push_back(arg.data());
	}

	zen::shader_compiler::CompilerOptions opts{};
	std::string checkDisassemblyPath{};
	const ParseResult parseResult{ ParseCompilerInvocation(static_cast<int32_t>(expandedArgv.size()), expandedArgv.data(), opts, checkDisassemblyPath) };
	if (parseResult == ParseResult::ShowedHelp)
	{
		return 0;
	}
	if (parseResult == ParseResult::Error)
	{
		return 1;
	}

	if (parseResult == ParseResult::CheckDisassembly)
	{
		// 検査器の単体テスト用: 逆アセンブリのテキストに検査だけを掛ける(コンパイラの出力の形に依存しない)。
		std::ifstream file{ checkDisassemblyPath, std::ios::binary };
		if (!file)
		{
			// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
			std::cerr << "[error] Failed to open disassembly: " << checkDisassemblyPath << "\n";
			return static_cast<int32_t>(zen::shader_compiler::CompilerExitCode::Error);
		}
		const std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
		const std::vector<std::string> mixed{ zen::shader_compiler::FindMixedNonUniformHandles(text) };
		for (const std::string& index : mixed)
		{
			std::cout << "[mixed] " << index << "\n";
		}
		return static_cast<int32_t>(mixed.empty()
			? zen::shader_compiler::CompilerExitCode::Success : zen::shader_compiler::CompilerExitCode::NonUniformCheckFailed);
	}

	return static_cast<int32_t>(zen::shader_compiler::CompileShaderArtifacts(opts));
}
