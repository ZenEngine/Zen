#pragma once

#include "ZenShaderCompilerOptions.h"

namespace zen::shader_compiler
{
	[[nodiscard]] CompilerExitCode CompileBytecode(const CompileOptions& opts);
}
