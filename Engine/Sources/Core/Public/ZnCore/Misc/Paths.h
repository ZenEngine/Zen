#pragma once

#include <ZnCore/CoreApi.h>

#include <ZnCore/Misc/Path.h>

namespace zen::Paths
{
	[[nodiscard]] ZNCORE_API Path ConvertToAbsolutePath(PathView path);
	[[nodiscard]] ZNCORE_API Path ExecutableDirectory();
	[[nodiscard]] ZNCORE_API Path EngineDirectory();
	[[nodiscard]] ZNCORE_API Path AssetDirectory();
	[[nodiscard]] ZNCORE_API Path SavedDirectory();

	ZNCORE_API void SetEngineDirectory(PathView directory);
	ZNCORE_API void ResetEngineDirectory();
}
