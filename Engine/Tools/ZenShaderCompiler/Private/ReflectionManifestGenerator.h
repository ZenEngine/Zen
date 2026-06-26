#pragma once

#include "ZenShaderCompilerOptions.h"

namespace zen::shader_compiler
{
	[[nodiscard]] bool GenerateReflectionManifest(const ReflectOptions& opts);
}
