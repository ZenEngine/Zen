#pragma once

#include <ZnCore/Misc/Path.h>

namespace zen::Paths
{
	[[nodiscard]] Path ConvertToAbsolutePath(PathView path);
	[[nodiscard]] Path ExecutableDirectory();
	[[nodiscard]] Path EngineDirectory();
	[[nodiscard]] Path AssetDirectory();
	[[nodiscard]] Path SavedDirectory();

	void SetEngineDirectory(PathView directory);
	void ResetEngineDirectory();
}
