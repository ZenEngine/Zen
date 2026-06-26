#pragma once

#include "ZenShaderCompilerOptions.h"

namespace zen::shader_compiler
{
	[[nodiscard]] bool CompileBytecode(const CompileOptions& opts);
}
