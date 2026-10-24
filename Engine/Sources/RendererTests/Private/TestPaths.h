#pragma once
// テストが参照する実データの場所(cook 済み Sandbox 等)。**exe の場所を基準**に解決する = CWD に依存しない
// (binaries 直下から起動しても binaries/win64/<config> から起動しても同じ場所を指す。旧: CWD 相対の候補列で silent skip していた)。
#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#endif

namespace zen::test
{
	/** 実行中の exe があるディレクトリ(取れなければ CWD)。 */
	[[nodiscard]] inline std::filesystem::path ExecutableDirectory()
	{
#if defined(_WIN32)
		wchar_t buffer[MAX_PATH]{};
		const DWORD length{ ::GetModuleFileNameW(nullptr, buffer, MAX_PATH) };
		if (length > 0 && length < MAX_PATH)
		{
			return std::filesystem::path{ buffer }.parent_path();
		}
#endif
		std::error_code ec{};
		return std::filesystem::current_path(ec);
	}

	/**
	* cook 済み Sandbox(Samples/Sandbox/Intermediate/Cooked)。exe = Engine/binaries/win64/<config>/ からの相対で探し、
	* 無ければ CWD 相対(リポジトリルート / binaries)も試す。見つからなければ空 = 呼び手が GTEST_SKIP する。
	*/
	[[nodiscard]] inline std::filesystem::path FindSandboxCookedDir()
	{
		std::error_code ec{};
		const std::filesystem::path relative{ L"Samples/Sandbox/Intermediate/Cooked" };
		const std::filesystem::path candidates[]{
			ExecutableDirectory() / L"../../../.." / relative, // exe = Engine/binaries/win64/<config>
			ExecutableDirectory() / L"../.." / relative,       // exe = Engine/binaries(直下起動)
			relative,                                          // CWD = リポジトリルート
		};
		for (const std::filesystem::path& candidate : candidates)
		{
			if (std::filesystem::exists(candidate, ec))
			{
				return std::filesystem::weakly_canonical(candidate, ec);
			}
		}
		return {};
	}
}
