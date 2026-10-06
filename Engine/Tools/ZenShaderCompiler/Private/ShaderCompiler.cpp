#include "ShaderCompiler.h"

#include <cctype>
#include <filesystem>
#include <iterator>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace zen::shader_compiler
{
	namespace
	{
		/** DXC へ渡す最適化レベルの引数(DownstreamArgs は 1 行 1 引数)。 */
		[[nodiscard]] const char* ToDxcOptimizationArg(const ShaderOptimization level) noexcept
		{
			switch (level)
			{
			case ShaderOptimization::O0: return "-O0";
			case ShaderOptimization::O1: return "-O1";
			case ShaderOptimization::O2: return "-O2";
			case ShaderOptimization::O3: return "-O3";
			}
			return "-O3";
		}

		[[nodiscard]] SlangCompileTarget ToSlangTarget(const BytecodeFormat format)
		{
			switch (format)
			{
			case BytecodeFormat::Dxil: { return SLANG_DXIL; }
			case BytecodeFormat::Spirv: { return SLANG_SPIRV; }
			case BytecodeFormat::Hlsl: { return SLANG_HLSL; }
			default: { return SLANG_DXIL; }
			}
		}

		[[nodiscard]] std::string ReadTextFile(const std::string& path)
		{
			std::ifstream ifs(path, std::ios::in | std::ios::binary);
			if (!ifs)
			{
				return {};
			}

			std::ostringstream stream{};
			stream << ifs.rdbuf();
			return stream.str();
		}

		[[nodiscard]] std::string MakeModuleName(const std::string& inputPath)
		{
			std::string name{ std::filesystem::path(inputPath).stem().string() };
			if (name.empty())
			{
				name = "ShaderModule";
			}

			for (char& c : name)
			{
				const unsigned char ch{ static_cast<unsigned char>(c) };
				if (!std::isalnum(ch) && c != '_')
				{
					c = '_';
				}
			}

			if (std::isdigit(static_cast<unsigned char>(name.front())))
			{
				name.insert(name.begin(), '_');
			}

			return name;
		}

		[[nodiscard]] bool CreateGlobalSession(Slang::ComPtr<slang::IGlobalSession>& globalSession)
		{
			const SlangResult result{ slang_createGlobalSession(SLANG_API_VERSION, globalSession.writeRef()) };
			if (SLANG_FAILED(result))
			{
				std::cerr << "[error] Failed to create Slang global session.\n";
				return false;
			}
			return true;
		}

		[[nodiscard]] bool CreateSession(
			slang::IGlobalSession* globalSession,
			const std::string& inputPath,
			const std::string& profile,
			const BytecodeFormat format,
			const std::vector<std::string>& defines,
			const std::vector<std::string>& extraSearchPaths,
			Slang::ComPtr<slang::ISession>& session)
		{
			if (globalSession == nullptr)
			{
				return false;
			}

			std::string inputDir{ std::filesystem::path(inputPath).parent_path().string() };
			std::vector<const char*> searchPaths{};
			if (!inputDir.empty())
			{
				searchPaths.push_back(inputDir.c_str());
			}
			// ソースルート等の追加検索パス(--search-path)。サブフォルダのエントリが
			// `import A.B.C`(= A/B/C.slang)をルート起点で解決できるようにする。
			for (const std::string& extraPath : extraSearchPaths)
			{
				if (!extraPath.empty())
				{
					searchPaths.push_back(extraPath.c_str());
				}
			}

			std::vector<std::string> macroNames{};
			std::vector<std::string> macroValues{};
			std::vector<slang::PreprocessorMacroDesc> macroDescs{};
			macroNames.reserve(defines.size());
			macroValues.reserve(defines.size());
			macroDescs.reserve(defines.size());
			for (const std::string& define : defines)
			{
				const size_t equals{ define.find('=') };
				macroNames.push_back(equals == std::string::npos ? define : define.substr(0, equals));
				macroValues.push_back(equals == std::string::npos ? "1" : define.substr(equals + 1));
				macroDescs.push_back({ macroNames.back().c_str(), macroValues.back().c_str() });
			}

			// 最適化は DXC に -O<n> を明示する(ShaderOptimization。製品は常に O3。構成では分けない)。
			// Slang 自身の IR 最適化は既定(Default)のまま: High / Maximal にすると VolumetricClouds.NoiseGen の
			// CsCloudCirrusTex / CsCloudBaseNoise の PSO 生成が 63ms→7.9s / 20ms→4.0s(RTX 3070、2026-10-06)に膨らみ、
			// GPU 時間は変わらなかった(MeshletPerfBenchmark 1080p で 0.7%)。Slang の -O は DXC の -O1/-O2/-O3 へ写るので、
			// DXC 側の最適化だけなら DownstreamArgs で直接渡すほうが副作用が無い。
			// 最適化を切る必要(S2H 等)が出たら ShaderOptimization を CLI 引数にする(ビルドキャッシュの鍵に含めること)。
			const char* const dxcArgs{ ToDxcOptimizationArg(kShaderOptimization) };
			const slang::CompilerOptionEntry compilerOptions[]
			{
				{ slang::CompilerOptionName::DownstreamArgs,
					slang::CompilerOptionValue{ .kind = slang::CompilerOptionValueKind::String, .stringValue0 = "dxc", .stringValue1 = dxcArgs } },
			};

			slang::TargetDesc targetDesc{};
			targetDesc.format = ToSlangTarget(format);
			targetDesc.profile = globalSession->findProfile(profile.c_str());
			if (format == BytecodeFormat::Dxil)
			{
				targetDesc.compilerOptionEntries = compilerOptions;
				targetDesc.compilerOptionEntryCount = static_cast<uint32_t>(std::size(compilerOptions));
			}

			slang::SessionDesc sessionDesc{};
			sessionDesc.targets = &targetDesc;
			sessionDesc.targetCount = 1;
			sessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
			sessionDesc.searchPaths = searchPaths.empty() ? nullptr : searchPaths.data();
			sessionDesc.searchPathCount = static_cast<SlangInt>(searchPaths.size());
			sessionDesc.preprocessorMacros = macroDescs.empty() ? nullptr : macroDescs.data();
			sessionDesc.preprocessorMacroCount = static_cast<SlangInt>(macroDescs.size());

			const SlangResult result{ globalSession->createSession(sessionDesc, session.writeRef()) };
			if (SLANG_FAILED(result))
			{
				std::cerr << "[error] Failed to create Slang session.\n";
				return false;
			}

			return true;
		}

		[[nodiscard]] bool LoadModule(
			slang::ISession* session,
			const std::string& inputPath,
			Slang::ComPtr<slang::IModule>& module)
		{
			if (session == nullptr)
			{
				return false;
			}

			const std::string source{ ReadTextFile(inputPath) };
			if (source.empty())
			{
				std::cerr << "[error] Failed to read shader source: " << inputPath << "\n";
				return false;
			}

			Slang::ComPtr<slang::IBlob> diagnostics{};
			const std::string moduleName{ MakeModuleName(inputPath) };
			module = session->loadModuleFromSourceString(
				moduleName.c_str(),
				inputPath.c_str(),
				source.c_str(),
				diagnostics.writeRef());
			PrintDiagnostics(diagnostics);

			if (module == nullptr)
			{
				std::cerr << "[error] Failed to load shader module: " << inputPath << "\n";
				return false;
			}

			return true;
		}

		[[nodiscard]] bool ComposeProgram(
			slang::ISession* session,
			slang::IModule* module,
			const std::string& entryPointName,
			Slang::ComPtr<slang::IEntryPoint>& entryPoint,
			Slang::ComPtr<slang::IComponentType>& program)
		{
			if (session == nullptr || module == nullptr)
			{
				return false;
			}

			if (entryPointName.empty())
			{
				const SlangInt32 entryPointCount{ module->getDefinedEntryPointCount() };
				if (entryPointCount <= 0)
				{
					program = module;
					return true;
				}

				std::vector<Slang::ComPtr<slang::IEntryPoint>> definedEntryPoints{};
				definedEntryPoints.resize(static_cast<size_t>(entryPointCount));

				std::vector<slang::IComponentType*> componentTypes{};
				componentTypes.reserve(static_cast<size_t>(entryPointCount) + 1);
				componentTypes.push_back(module);

				for (SlangInt32 i{ 0 }; i < entryPointCount; ++i)
				{
					const SlangResult result{
						module->getDefinedEntryPoint(i, definedEntryPoints[static_cast<size_t>(i)].writeRef())
					};
					if (SLANG_FAILED(result) || definedEntryPoints[static_cast<size_t>(i)] == nullptr)
					{
						std::cerr << "[error] Failed to get defined entry point at index " << i << ".\n";
						return false;
					}
					componentTypes.push_back(definedEntryPoints[static_cast<size_t>(i)]);
				}

				Slang::ComPtr<slang::IBlob> diagnostics{};
				const SlangResult result{
					session->createCompositeComponentType(
						componentTypes.data(),
						static_cast<SlangInt>(componentTypes.size()),
						program.writeRef(),
						diagnostics.writeRef())
				};
				PrintDiagnostics(diagnostics);

				if (SLANG_FAILED(result) || program == nullptr)
				{
					std::cerr << "[error] Failed to compose Slang program.\n";
					return false;
				}

				return true;
			}

			const SlangResult entryPointResult{
				module->findEntryPointByName(entryPointName.c_str(), entryPoint.writeRef())
			};
			if (SLANG_FAILED(entryPointResult) || entryPoint == nullptr)
			{
				std::cerr << "[error] Failed to find entry point: " << entryPointName << "\n";
				return false;
			}

			slang::IComponentType* componentTypes[]{ module, entryPoint };
			Slang::ComPtr<slang::IBlob> diagnostics{};
			const SlangResult composeResult{
				session->createCompositeComponentType(
					componentTypes,
					2,
					program.writeRef(),
					diagnostics.writeRef())
			};
			PrintDiagnostics(diagnostics);

			if (SLANG_FAILED(composeResult) || program == nullptr)
			{
				std::cerr << "[error] Failed to compose Slang program.\n";
				return false;
			}

			return true;
		}
	}

	void PrintDiagnostics(slang::IBlob* diagnostics)
	{
		if (diagnostics == nullptr || diagnostics->getBufferSize() == 0)
		{
			return;
		}

		const char* text{ static_cast<const char*>(diagnostics->getBufferPointer()) };
		if (text != nullptr)
		{
			std::cerr << text;
		}
	}

	bool BuildShaderProgram(
		const std::string& inputPath,
		const std::string& entryPoint,
		const std::string& profile,
		const BytecodeFormat format,
		const std::vector<std::string>& defines,
		const std::vector<std::string>& searchPaths,
		ShaderProgram& outProgram)
	{
		if (!CreateGlobalSession(outProgram.globalSession))
		{
			return false;
		}
		if (!CreateSession(outProgram.globalSession, inputPath, profile, format, defines, searchPaths, outProgram.session))
		{
			return false;
		}
		if (!LoadModule(outProgram.session, inputPath, outProgram.module))
		{
			return false;
		}
		if (!ComposeProgram(outProgram.session, outProgram.module, entryPoint, outProgram.entryPoint, outProgram.program))
		{
			return false;
		}

		Slang::ComPtr<slang::IBlob> diagnostics{};
		const SlangResult linkResult{ outProgram.program->link(outProgram.linkedProgram.writeRef(), diagnostics.writeRef()) };
		PrintDiagnostics(diagnostics);
		if (SLANG_FAILED(linkResult) || outProgram.linkedProgram == nullptr)
		{
			std::cerr << "[error] Failed to link Slang program.\n";
			return false;
		}

		outProgram.layout = outProgram.linkedProgram->getLayout(0, diagnostics.writeRef());
		PrintDiagnostics(diagnostics);
		if (outProgram.layout == nullptr)
		{
			std::cerr << "[error] Failed to get Slang reflection layout.\n";
			return false;
		}

		return true;
	}

	bool GetEntryPointCode(
		slang::IComponentType* linkedProgram,
		Slang::ComPtr<slang::IBlob>& outCode)
	{
		if (linkedProgram == nullptr)
		{
			return false;
		}

		Slang::ComPtr<slang::IBlob> diagnostics{};
		const SlangResult result{ linkedProgram->getEntryPointCode(0, 0, outCode.writeRef(), diagnostics.writeRef()) };
		PrintDiagnostics(diagnostics);
		if (SLANG_FAILED(result) || outCode == nullptr)
		{
			std::cerr << "[error] Failed to get shader bytecode.\n";
			return false;
		}

		return true;
	}
}
