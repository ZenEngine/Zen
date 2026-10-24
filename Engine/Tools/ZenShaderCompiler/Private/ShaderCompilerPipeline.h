#pragma once

#include "ZenShaderCompilerOptions.h"

namespace zen::shader_compiler
{
	[[nodiscard]] CompilerExitCode CompileShaderArtifacts(const CompilerOptions& opts);
}
