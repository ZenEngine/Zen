#pragma once

#include <ZnCore/CoreApi.h>

#include <ZnCore/Misc/Path.h>

namespace zen::Paths
{
	[[nodiscard]] ZNCORE_API Path ConvertToAbsolutePath(PathView path);
	[[nodiscard]] ZNCORE_API Path ExecutableDirectory();
	[[nodiscard]] ZNCORE_API Path EngineDirectory();
	[[nodiscard]] ZNCORE_API Path AssetDirectory();

	/// エンジンの Saved(ログ・中間物など、エンジン固有の出力)。= EngineDirectory/Saved。
	[[nodiscard]] ZNCORE_API Path SavedDirectory();

	/// プロジェクトルート(UE の FPaths::ProjectDir 相当)。既定は Engine の親=リポジトリルート。
	/// 将来 SetProjectDirectory で明示指定可能。
	[[nodiscard]] ZNCORE_API Path ProjectDirectory();

	/// プロジェクトの Saved(キャプチャ・スクショなどプロジェクト固有の出力)。= ProjectDirectory/Saved。
	[[nodiscard]] ZNCORE_API Path ProjectSavedDirectory();

	ZNCORE_API void SetEngineDirectory(PathView directory);
	ZNCORE_API void ResetEngineDirectory();

	ZNCORE_API void SetProjectDirectory(PathView directory);
	ZNCORE_API void ResetProjectDirectory();
}
