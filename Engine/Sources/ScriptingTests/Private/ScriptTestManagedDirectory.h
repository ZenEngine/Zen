#pragma once
#include <ZnScripting/ScriptHost.h>
#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnCore/Misc/Path.h>

#include <filesystem>
#include <string>

namespace zen::test
{
	/**
	* ScriptingTests が読む C# の成果物の置き場 = <テスト exe の場所>/managed-tests。
	* ScriptingTests のビルド前に ZenManaged / Zen.StateMachine をここへ作る(ScriptingTests.sharpmake.cs)。
	* ランタイム・エディタが読む <Engine>/binaries/managed とは別 = それらが DLL を読み込み中でもテストのビルドがロックに当たらない。
	*/
	[[nodiscard]] inline std::filesystem::path ScriptTestManagedDirectory()
	{
		// Windows ヘッダを各テストへ持ち込まないよう、exe の場所は Core から取る(区切りは OS の形へ揃える)。
		const Path exeDirectory{ PlatformProcess::ExecutableDirectory() };
		std::filesystem::path directory{ std::u8string(exeDirectory.GetData(), static_cast<size_t>(exeDirectory.Len())) };
		directory /= L"managed-tests";
		directory.make_preferred();
		return directory;
	}

	/**
	* テスト用の ScriptHost の起動設定。managedDirectory をテスト専用の置き場(ScriptTestManagedDirectory)へ向けてある。
	* ScriptingTests は ScriptHostDesc{} を直接使わず、必ずこれから始める(既定解決の <binaries>/managed を読まないため)。
	*/
	[[nodiscard]] inline ScriptHostDesc ScriptTestHostDesc()
	{
		ScriptHostDesc desc{};
		desc.managedDirectory = ScriptTestManagedDirectory().u8string();
		return desc;
	}
}
