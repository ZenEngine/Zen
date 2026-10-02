#pragma once
#include <ZnCore/Windows/WindowsWrapper.h> // GetEnvironmentVariableW / SetEnvironmentVariableW / GetModuleFileNameW

#include <filesystem>

namespace zen::test
{
	/**
	* ScriptingTests が読む C# の成果物の置き場 = <テスト exe の場所>/managed-tests。
	* ScriptingTests のビルド前に ZenManaged / Zen.StateMachine をここへ作る(ScriptingTests.sharpmake.cs)。
	* ランタイム・エディタが読む <Engine>/binaries/managed とは別 = それらが DLL を読み込み中でもテストのビルドがロックに当たらない。
	*/
	[[nodiscard]] inline std::filesystem::path ScriptTestManagedDirectory()
	{
		wchar_t exePath[MAX_PATH]{};
		GetModuleFileNameW(nullptr, exePath, MAX_PATH);
		return std::filesystem::path{ exePath }.parent_path() / L"managed-tests";
	}

	/**
	* ScriptHost の既定の解決先(ZEN_MANAGED_DIR)をテスト専用の置き場へ向ける。main の最初に 1 回呼ぶ。
	* 既に ZEN_MANAGED_DIR が設定されていれば、その指定を尊重して何もしない。
	*/
	inline void UseScriptTestManagedDirectory()
	{
		wchar_t existing[2]{};
		if (GetEnvironmentVariableW(L"ZEN_MANAGED_DIR", existing, 2) != 0)
		{
			return;
		}
		SetEnvironmentVariableW(L"ZEN_MANAGED_DIR", ScriptTestManagedDirectory().c_str());
	}
}
