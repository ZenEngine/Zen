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

	/// プロジェクトルート。既定は Engine の親=リポジトリルート。
	/// 将来 SetProjectDirectory で明示指定可能。
	[[nodiscard]] ZNCORE_API Path ProjectDirectory();

	/// プロジェクトの Saved(キャプチャ・スクショなどプロジェクト固有の出力)。= ProjectDirectory/Saved。
	[[nodiscard]] ZNCORE_API Path ProjectSavedDirectory();

	/// ユーザーごとのデータの置き場所(ユーザー設定・セーブ。Docs/Design/UserSettings.md §2・SaveGame.md §7)。
	/// Windows = %LOCALAPPDATA%/Zen/<プロジェクトのフォルダ名>。取れなければ ProjectSavedDirectory/User。
	[[nodiscard]] ZNCORE_API Path UserDataDirectory();

	ZNCORE_API void SetEngineDirectory(PathView directory);
	ZNCORE_API void ResetEngineDirectory();

	ZNCORE_API void SetProjectDirectory(PathView directory);
	ZNCORE_API void ResetProjectDirectory();
}
