#pragma once

#include "ZenShaderCompilerOptions.h"

namespace zen::shader_compiler
{
	[[nodiscard]] bool CompileShaderArtifacts(const CompilerOptions& opts);
}
