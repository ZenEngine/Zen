#pragma once

#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#include <ZnCore/Windows/WindowsWrapper.h> // NOMINMAX / WIN32_LEAN_AND_MEAN 付き
#endif

namespace zen::test
{
	/**
	 * リポジトリのルート(AGENTS.md がある所)。テスト exe の場所から親をたどって探す。見つからなければ空。
	 * 空は「探せなかった」なので、呼び出し側は SKIP ではなく失敗にする(「データが無い」と区別する)。
	 * テストがリポジトリ内のファイル(Samples の cooked 出力など)を読むときに使い、ドライブや作業フォルダを決め打ちしない。
	 */
	[[nodiscard]] inline std::filesystem::path RepositoryRoot()
	{
		std::filesystem::path directory{};
#if defined(_WIN32)
		wchar_t exePath[MAX_PATH]{};
		const DWORD length{ ::GetModuleFileNameW(nullptr, exePath, MAX_PATH) };
		if (length == 0 || length >= MAX_PATH)
		{
			return {};
		}
		directory = std::filesystem::path{ exePath }.parent_path();
#else
		std::error_code error{};
		directory = std::filesystem::read_symlink("/proc/self/exe", error).parent_path();
		if (error)
		{
			return {};
		}
#endif
		for (; !directory.empty(); directory = directory.parent_path())
		{
			std::error_code error{};
			if (std::filesystem::is_regular_file(directory / "AGENTS.md", error))
			{
				return directory;
			}
			if (directory == directory.parent_path())
			{
				break;
			}
		}
		return {};
	}
}
