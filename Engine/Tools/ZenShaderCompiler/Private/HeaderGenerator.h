#pragma once

#include "ZenShaderCompilerOptions.h"

namespace zen::shader_compiler
{
	[[nodiscard]] bool GenerateHeader(const GenerateOptions& opts);
}
