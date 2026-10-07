#include "ShaderBytecodeCompiler.h"

#include "DxilNonUniformCheck.h"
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
			// 書き込み・閉じる時の失敗(容量不足など)も失敗にする(不完全な DXIL を成功扱いにしない)。
			ofs.close();
			if (ofs.fail())
			{
				// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
				std::cerr << "[error] Failed to write output file: " << path << "\n";
				return false;
			}
			return true;
		}
	}

	CompilerExitCode CompileBytecode(const CompileOptions& opts)
	{
		if (opts.entryPoint.empty())
		{
			std::cerr << "[error] compile requires --entry <name>.\n";
			return CompilerExitCode::Error;
		}

		ShaderProgram program{};
		if (!BuildShaderProgram(opts.inputPath, opts.entryPoint, opts.profile, opts.format, opts.optimization, opts.defines, opts.searchPaths, program))
		{
			return CompilerExitCode::Error;
		}

		Slang::ComPtr<slang::IBlob> code{};
		if (!GetEntryPointCode(program.linkedProgram, code))
		{
			return CompilerExitCode::Error;
		}

		// DXIL は「nonuniform の印が一部のハンドルから消えた」形を検査する(DxilNonUniformCheck.h)。
		// 失敗なら出力を書かない = ビルドが止まり、次のビルドでも作り直される。
		if (opts.format == BytecodeFormat::Dxil)
		{
			std::string error{};
			const NonUniformCheckResult check{ CheckDxilNonUniformConsistency(code->getBufferPointer(), code->getBufferSize(), error) };
			if (check != NonUniformCheckResult::Consistent)
			{
				// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
				std::cerr << "[error] " << opts.inputPath << " (" << opts.entryPoint << "): " << error << "\n";
				return check == NonUniformCheckResult::Mixed ? CompilerExitCode::NonUniformCheckFailed : CompilerExitCode::Error;
			}
		}

		if (!WriteBinaryFile(opts.outputPath, code))
		{
			return CompilerExitCode::Error;
		}
		std::cout << "[done] Compiled " << opts.outputPath << "\n";
		return CompilerExitCode::Success;
	}
}
