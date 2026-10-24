#pragma once

#include <string>

namespace zen::shader_compiler
{
	[[nodiscard]] bool WriteShaderBinary(
		const std::string& outputPath,
		const std::string& reflectionPath,
		const std::string& bytecodePath);
}
